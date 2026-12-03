#include "Hair/HairRuntime.h"

#include "Hair/HairBsdfShared.h"
#include "Hair/HairContactShared.h"
#include "Hair/HairGridShared.h"
#include "Hair/HairRodShared.h"
#include "Hair/HairScatterShared.h"

#include "HairGpuBuffers.h"

#include "Hair/AlembicGroomReader.h"
#include "Hair/GroomBuilder.h"
#include "Hair/GroomFile.h"
#include "Hair/GroomRig.h"
#include "Hair/HairFileReader.h"
#include "Hair/HairMeshField.h"
#include "Hair/HairMeshFieldShared.h"

#include <BasicRenderer/Assets/Geometry/MeshInstance.h>
#include <BasicRenderer/Extensions/MeshCollisionProxy.h>
#include <BasicRenderer/Extensions/RenderDeviceAccess.h>
#include <BasicRenderer/Diagnostics/ReadbackCaptures.h>
#include <BasicRenderer/Extensions/SceneEntityRenderState.h>
#include <BasicRenderer/Extensions/UpscalerReactiveMask.h>
#include <BasicRenderer/Extensions/VirtualShadowCasterProvider.h>
#include <BasicRenderer/Renderer.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>
#include <BasicRenderer/Scene/Components.h>
#include <BasicRenderer/Scene/Scene.h>

#include <ORGModuleServices/BufferImage.h>
#include <rhi_interop_dx12.h>

#include <DirectXMath.h>
#include <flecs.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <utility>

namespace br::hair {

namespace {

using namespace DirectX;

constexpr std::size_t kUploadChunkBytes = 4u * 1024u * 1024u;
constexpr std::uint64_t kSelfCheckFrameInterval = 4u;
constexpr std::uint64_t kNoFrame = ~0ull;
// float4 rows of Hair.SimScratch a guide row has: the rod solver's factors between its sweeps (hairRod.hlsli).
constexpr std::uint32_t kSimScratchStride = 13u; // stage 4 M3: 8 -> 9; step S10a: 9 -> 12 (the guarded substep's kept state); S10e: 13 (a field's second face)

// Step S10a: a float in [0, 65504] as an IEEE half (round to nearest even on the dropped bits), for values the shaders read with
// f16tof32 (Hair.GuideRodRest's packed `mass`). Non-finite or negative values give 0.
std::uint16_t HairFloatToHalf(float value)
{
    if (!(value > 0.0f)) return 0u;
    if (value >= 65504.0f) return 0x7BFFu;
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    const int exponent = static_cast<int>((bits >> 23u) & 0xFFu) - 127 + 15;
    if (exponent <= 0) {
        // Subnormal half: the mantissa with its leading one, shifted.
        if (exponent < -10) return 0u;
        const std::uint32_t mantissa = (bits & 0x7FFFFFu) | 0x800000u;
        const int shift = 14 - exponent;
        std::uint32_t half = mantissa >> shift;
        const std::uint32_t rest = mantissa & ((1u << shift) - 1u), halfway = 1u << (shift - 1);
        if (rest > halfway || (rest == halfway && (half & 1u))) ++half;
        return static_cast<std::uint16_t>(half);
    }
    std::uint32_t half = (static_cast<std::uint32_t>(exponent) << 10u) | ((bits >> 13u) & 0x3FFu);
    const std::uint32_t rest = bits & 0x1FFFu;
    if (rest > 0x1000u || (rest == 0x1000u && (half & 1u))) ++half;
    return static_cast<std::uint16_t>(half);
}

struct Asset {
    BuiltGroom groom;
    std::string source;
    RodStiffeningStats stiffening; // what hair.load rod_stiffen did (step S4a)
    std::optional<RodInverseApplyStats> inverse; // what hair.load rod_inverse did (step S4b)
    // Step S17e: the fast solver's sag-free rest state by guide row (ApplyFastRest), uploaded to Hair.GuideRestPoints' second half.
    std::vector<Float3> fastBend;
    std::vector<float> fastStiffness;
    FastRestApplyStats fastRest;
    HairRuntime::AssetVariationInfo variation;   // step S6: the guides' material factors and the groom's checksum, as loaded
    std::uint32_t clusterBase = 0u;
    float maxStrandWidth = 0.0f; // the widest strand's diameter, rest space
    std::uint32_t strandBase = 0u;
    std::uint32_t guideBase = 0u;
    std::uint32_t pointBase = 0u;
    std::uint32_t guideRestBase = 0u; // HairGuideRodRest rows: guidePointCount of them
    std::uint32_t tieBase = 0u;       // step S7: its first row of Hair.Ties
    bool rig = false;                 // step S7: it has guide constraints (HAIR_SIM_FLAG_RIG)
    HairSolver solver = HairSolver::Rod; // step S17b: its instances' solver when attached (hair.load solver)
    std::vector<HairGuidePointRange> guidePointRanges; // by rank: where a guide's points are in an instance's guide state
    std::uint32_t guidePointCount = 0u;                // the guide state rows an instance of this groom needs
    // Simulation LOD: the level each guide is simulated from (0 for level 0, level + random offset above), ascending,
    // and the points of the guides up to and including each.
    std::vector<float> guideThresholds;
    std::vector<std::uint32_t> guideThresholdPoints;
    // The guide points simulated at simulation level `level`.
    std::uint32_t SimulatedPoints(float level) const
    {
        if (!(level > 0.0f)) return 0u;
        const auto count = std::ranges::upper_bound(guideThresholds, level) - guideThresholds.begin();
        return count == 0 ? 0u : guideThresholdPoints[static_cast<std::size_t>(count) - 1u];
    }
    // The radius of a sphere about the middle of the groom's bounds that holds every cluster's bounding sphere, in rest
    // space: what the select pass tests cluster by cluster, as one sphere.
    float cullRadius = 0.0f;
    bool hasSkinBindings = false; // built with a scalp mesh: the roots carry real joints and weights
    bool ownGuides = false;       // step S4f: some guide's rest points are not its strand's (HAIR_SIM_FLAG_OWN_GUIDES)
    bool uploaded = false;
    std::vector<float> guideMetric; // step S4f: the guide view's file metric by rank (HAIR_GUIDE_METRIC_FILE), uploaded once
    bool guideMetricUploaded = true;
    // The collective grid (step S5): the fibre length (groom space, metres) each guide rest row stands for, uploaded as
    // Hair.GuideRestPoints' w (GuideFibreLengths), its mean over the rows, and the radius about the middle of the bounds
    // that no strand can leave (its root's distance plus its length): the grid's half extent.
    std::vector<float> guideFibre;
    // Stage 4 M3: each guide rest row's fibre alignment (GuideFibreAlignments), uploaded in Hair.GuideRodRest's `mass`.
    std::vector<float> guideAlignment;
    // Step S10b: each guide's lock radius (GuideContactRadii, groom units), uploaded as Hair.GuideContactRadii.
    std::vector<float> guideContactRadius;
    // Step S10a: the drag's exposure measured from the groom's fibre spacing (GroomDragExposure, at the load's metres a unit).
    GroomExposure exposure;
    float meanGuideFibre = 0.0f;
    float gridRadius = 0.0f;
    // Stage 4 M1: the root mean square of the transmittance last measured on a gridded instance of this asset
    // (HAIR_SIM_METRIC_AIR_*), which its instances without a grid (the far tier) take; 1 before any.
    float airTransmittance = 1.0f;
    // Step S8a (hair.load scalp): the strands FitGroomToScalp moved and its largest root move (groom units).
    std::uint32_t scalpFitted = 0u;
    float scalpLargestMove = 0.0f;
};

// Step S8a: a mesh collider's field (step S11d: shared by every instance and scene collider that asks for the same entity and
// settings; State::fields owns it, row = its row of Hair.MeshColliders). Its entity and proxy are found on the scene thread; its
// rows are placed and its field built on the render thread (State::PlanColliders).
struct MeshField {
    HairMeshColliderRequest request;
    std::uint32_t row = HAIR_INVALID_INDEX;
    std::uint64_t sceneID = 0u;
    std::shared_ptr<Skeleton> skeleton;         // its entity's pose, when its meshes are skinned
    std::shared_ptr<const MeshFieldMesh> mesh;  // every proxy of the entity's meshes, merged
    std::uint32_t sourceTriangles = 0u;
    std::string error;                          // set: failed
    std::uint32_t vertexBase = HAIR_INVALID_INDEX;
    std::uint32_t triangleBase = HAIR_INVALID_INDEX;
    std::uint32_t cellBase = HAIR_INVALID_INDEX; // its slots of field cells (two when skinned), slotCells each
    std::uint32_t slotCells = 0u;
    std::uint32_t slots = 0u;
    MeshFieldBox box;
    Float3 boxLow{};                            // the mesh-space bounds its box was fitted to (a change makes it again)
    Float3 boxHigh{};
    float voxelMetres = 0.0f;
    std::uint32_t slot = 0u;                    // the slot its field was last built into
    std::uint64_t builtFrame = kNoFrame;
    std::uint64_t builds = 0u;
    std::vector<XMFLOAT4X4> palette;            // the skin matrices its field was last built with
    HairMeshColliderGPU gpu{};
    bool gpuValid = false;
    // This frame (State::PlanColliders): its Hair.SceneColliders row, the instances whose lists name it, whether one of them is
    // simulated, and whether it is built for the first time (its users' guides asleep wake).
    std::uint32_t definition = HAIR_INVALID_INDEX;
    std::uint32_t users = 0u;
    bool usedBySimulated = false;
    bool firstBuild = false;
};

// Step S11d: a collider of the scene (hair.scene_colliders), its entity (and skeleton, for a bone) found on the scene thread, its
// field (shared), and its world box the frame before (the CPU broad phase sweeps it).
struct SceneCollider {
    HairSceneColliderRequest request;
    std::uint64_t sceneID = 0u;
    std::shared_ptr<Skeleton> skeleton;
    std::shared_ptr<MeshField> field;
    std::string error;
    Float3 lastLow{};
    Float3 lastHigh{};
    bool lastValid = false;
    // New since hair.scene_colliders set it: an instance whose list it first enters wakes its guides asleep (step S10f: a still
    // collider put over sleeping hair moves nothing that would wake them). One that enters a list by moving wakes only the guides
    // near its path (its moved flag, the rest test).
    bool fresh = true;
};

// Step S11d: an entity some collider follows, and its row of Hair.SimPrevious (after the instances'): the model the frame before
// bound, as an instance's own (step S10e), so that its colliders start the frame where the hair was left.
struct ColliderEntity {
    std::uint64_t sceneID = 0u;
    XMFLOAT4X4 publishedModel{};
    bool publishedModelValid = false;
    XMFLOAT4X4 simPreviousModel{};
    std::uint64_t usedFrame = kNoFrame;
};

// Step S11d: the field for an entity and settings, shared: an existing one, or a new one in a free row (null without one).
std::shared_ptr<MeshField> FindOrMakeField(std::vector<std::shared_ptr<MeshField>>& fields, std::uint32_t capacity,
    const HairMeshColliderRequest& request)
{
    for (const auto& field : fields) {
        if (field && field->request == request) return field;
    }
    std::uint32_t row = 0u;
    while (row < fields.size() && fields[row]) ++row;
    if (row >= capacity) return nullptr;
    if (row == fields.size()) fields.emplace_back();
    auto field = std::make_shared<MeshField>();
    field->request = request;
    field->request.add = false;
    field->row = row;
    fields[row] = field;
    return field;
}

HairMeshColliderRequest ClampFieldRequest(HairMeshColliderRequest request)
{
    request.voxelMetres = (std::max)(request.voxelMetres, 2.0e-4f);
    request.maxResolution = std::clamp(request.maxResolution, 4u, 256u);
    request.marginMetres = (std::max)(request.marginMetres, 0.0f);
    request.add = false;
    return request;
}

struct Instance {
    HairInstanceInfo info;
    std::uint64_t stableSceneID = 0u;
    std::uint32_t attachBone = HAIR_INVALID_INDEX;
    std::shared_ptr<Skeleton> skeleton; // the entity's pose instance, in Bone and PerRoot mode
    // Its rows of guide state while it holds any (HairGuideRowStats): simulated, or keeping the shape it stopped with.
    std::uint32_t guideRowBase = HAIR_INVALID_INDEX;
    std::uint32_t guideRowCount = 0u;
    std::vector<HairCollider> colliders;
    // Step S11d: whether its colliders or mesh colliders changed since its list was last planned (State::PlanColliders): its
    // guides asleep wake then (step S10f: a still collider put over sleeping hair moves nothing that would wake it).
    bool collidersChanged = true;
    bool collidersWake = false; // this frame: its guides asleep wake (collidersChanged, or a field of its list built the first time)
    std::uint32_t tieReleased = 0u; // step S7: the ties hair.tie released (HairInstanceGPU::tieReleased)
    // The entity its `body` colliders follow (SetColliders), found by name on the scene thread (bodySceneID 0 until then), and
    // (step S11d) each collider's own `entity` (colliderSceneIDs, parallel to colliders; 0 for none or not found yet).
    std::string bodyEntity;
    std::uint64_t bodySceneID = 0u;
    std::vector<std::uint64_t> colliderSceneIDs;
    // Step S11d: its collider list this frame (Hair.ColliderLists entries: HairSceneColliderGPU rows, HAIR_COLLIDER_LIST_OWN), what
    // the list buffer holds for it, how many of the entries are fields, and its reach (world box) the frame before, for the
    // broad phase of the scene's colliders.
    std::vector<std::uint32_t> colliderList;
    std::vector<std::uint32_t> uploadedColliderList;
    // Step S11e: each list entry's entity name and whether it is a field (parallel to colliderList), for its cover's collider.
    std::vector<std::string> colliderListEntities;
    std::vector<std::uint8_t> colliderListFields;
    // Step S11e (hair.cover): its cover, phase HAIR_COVER_EQUIP, _HELD or _RELEASE (0: none), the simulated seconds into the phase, the
    // equip's first frame still to come (START), its rows of Hair.CoverPins, and the slot and blend shares of the last frame.
    struct Cover {
        HairCoverRequest request;
        std::uint32_t phase = 0u;
        double seconds = 0.0;
        bool start = false;
        std::uint32_t pinBase = HAIR_INVALID_INDEX;
        std::uint32_t pinRows = 0u;
        std::uint32_t slot = HAIR_INVALID_INDEX;
        bool found = false; // its collider was listed since the cover was asked for
        float share = 0.0f;
    };
    Cover cover;
    struct ColliderBox {
        Float3 low{};
        Float3 high{};
        bool valid = false;
    };
    std::vector<ColliderBox> colliderBoxes; // its own colliders' world boxes the frame before (the reach cull sweeps them)
    bool colliderListUploaded = false;
    std::uint32_t listFields = 0u;
    Float3 reachLow{};
    Float3 reachHigh{};
    bool reachValid = false;
    bool simResetRequested = false;            // by ResetSimulation or by turning the simulation on
    // Simulation LOD (PlanSimLevels).
    bool simActive = false;        // simulated: its guide state is live
    float simLevel = 0.0f;         // sFrac
    float simTarget = 0.0f;        // what sFrac moves toward
    float simForceLevel = -1.0f;   // >= 0: SetInstanceSimLevel's
    bool simMoving = false;        // sFrac is on its way to simTarget
    float simCoverage = 0.0f;
    float simViewExtent = 0.0f;    // OnScreenExtent of its bounds this frame
    float simDistance = 0.0f;      // step S9: its bounds' middle from the main camera, metres (0: not known)
    bool simStarted = false;       // step S9: it started being simulated this frame
    bool simInView = false;        // a view shows part of it: it is to be simulated at the level its size there asks for
    bool simUnseen = false;        // not simulated this frame only because no view shows it (HAIR_SIM_FLAG_UNSEEN)
    bool simPlanned = false;       // PlanSimLevels looked at it this frame: its entity is drawn
    bool simStarved = false;       // in view and to be simulated, but there were no guide rows for it: it follows rigidly
    bool simUnsettled = false;     // out of view, would settle unseen, but there were no free guide rows for it
    // Its guide rows were taken back with its shape (or its unseen settle) lost: it is not settled out of view again,
    // and starts from its rigid pose when a view shows it. Cleared by that start, and when it is too small to simulate.
    bool simEvicted = false;
    double simLastSimulated = 0.0; // State::guideClock when it was last simulated: how old a kept shape is (guideKeepSeconds)
    double simOutOfViewSeconds = 0.0; // simulated time since a view last showed it
    double simSettledSeconds = 0.0;   // simulated time since it last started from its rigid pose
    // Its guide rows hold the shape an earlier simulated frame left: it starts again from that and not from the rigid
    // pose. Only while it holds rows: taking them back clears this.
    bool simStateValid = false;
    double simOffSeconds = 0.0;    // simulated time spent at level 0 while active: the guides' blend back to the rigid pose
    // Step S9: its crowd tier (HAIR_SIM_TIER_*), the simulated time it has spent in it, how far its strands are guided (the
    // near tier's guided interpolation, ramped), and its scratch rows of the last frame it was simulated in.
    std::uint32_t tier = HAIR_SIM_TIER_NEAR;
    double tierSeconds = 0.0;
    float pgiTierWeight = 1.0f;
    std::uint32_t lastScratchBase = HAIR_INVALID_INDEX;
    std::uint32_t lastScratchRows = 0u;
    // The entity's model matrix in the per-object version the frame before bound (State::TrackPublication).
    XMFLOAT4X4 publishedModel{};
    bool publishedModelValid = false;
    // Hair.SimPrevious's row this frame: publishedModel as it was before this frame (any attach mode, with or without
    // followPublication; step S10e); all zeros keeps the renderer's previous model.
    XMFLOAT4X4 simPreviousModel{};
    // The highest sFrac of this stretch of simulated time and of the one before, each as long as a demotion takes: a
    // guide the level no longer asks for is still simulated that long, so these say which levels can have such a guide.
    float simHighLevel = 0.0f;
    float simHighLevelBefore = 0.0f;
    double simHighSeconds = 0.0;
    std::uint64_t simulatedFrame = kNoFrame;   // the last frame its guides were simulated in
    HairSimMetrics simMetrics;                 // the newest readback
    HairInstanceGPU gpu{};
    float gridKilogramsPerUnit = 0.0f; // step S5: what a mass unit of its grid weighs this frame
    // Stage 4 M2: its grid's cells, held from frame to frame while it keeps a grid of the same size (a field persists in them),
    // and whether they are below HairCapacities::airCells (where a field can be); its local air field: how far its guides read
    // it (ramped), the grid frames and simulated seconds since it last stepped, and whether it starts again in its next step.
    std::uint32_t gridBlockBase = HAIR_INVALID_INDEX;
    std::uint32_t gridBlockCells = 0u;
    bool gridBlockAir = false;
    // Step S10b: its contact rows (HairCapacities::contactRows), held while it has guide contacts.
    std::uint32_t contactBlockBase = HAIR_INVALID_INDEX;
    std::uint32_t contactBlockRows = 0u;
    bool contactRefusalLogged = false; // why it has none, once
    // Step S17b: the solver it was simulated by in the last frame (HAIR_SOLVER_*).
    std::uint32_t simSolver = HAIR_SOLVER_ROD;
    bool simFarFast = false; // the fast solver as the far tier's (hair.sim tier_far_fast) or for want of scratch rows
    float airFieldWeight = 0.0f;
    std::uint32_t airFrames = 0u;
    double airPendingSeconds = 0.0;
    bool airFieldReset = true;
    std::uint64_t gridRestFrame = kNoFrame; // step S5: the frame it was last reset in, until its grid measured the rest frame after it
    bool gpuValid = false; // `gpu` is what the instance buffer holds
    // The material its rows of the scatter table were made for (PlanVolumes).
    HairBsdfMaterial scatterMaterial{};
    bool scatterValid = false;
    // Self-check only: the skin matrices (inverse bind * pose) the previous frame's dispatch read. One matrix in Bone
    // mode, the whole palette in PerRoot mode.
    std::vector<XMFLOAT4X4> previousSkin;
    std::uint64_t previousSkinFrame = kNoFrame;
    // Step S8a: its mesh colliders (SetMeshCollider; step S11d: several, each a field shared per entity and settings).
    std::vector<std::shared_ptr<MeshField>> meshFields;
};

// One root of a self-check: where its row is and what the CPU expects there.
struct ExpectedRoot {
    std::uint32_t instance = 0u;
    std::uint32_t row = 0u;
    bool skinned = false;
    bool hasPrevious = false;
    bool unknown = false; // the CPU could not tell what the dispatch read
    HairRootFrame current{};
    HairRootFrame previous{};
};

// Contiguous row ranges out of one buffer: first fit, merged when freed, never moved.
struct RowAllocator {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> free; // offset and count, ascending, no two adjacent
    std::uint32_t capacity = 0u;
    std::uint32_t used = 0u;
    std::uint32_t highWater = 0u;

    void Reset(std::uint32_t rows)
    {
        capacity = rows;
        used = 0u;
        free.clear();
        if (rows != 0u) free.emplace_back(0u, rows);
    }
    std::optional<std::uint32_t> Allocate(std::uint32_t count)
    {
        if (count == 0u) return 0u;
        for (auto range = free.begin(); range != free.end(); ++range) {
            if (range->second < count) continue;
            const std::uint32_t offset = range->first;
            range->first += count;
            range->second -= count;
            if (range->second == 0u) free.erase(range);
            used += count;
            highWater = (std::max)(highWater, used);
            return offset;
        }
        return std::nullopt;
    }
    void Free(std::uint32_t offset, std::uint32_t count)
    {
        if (count == 0u) return;
        auto range = free.insert(std::ranges::lower_bound(free, offset, {}, &std::pair<std::uint32_t, std::uint32_t>::first),
            { offset, count });
        if (range + 1 != free.end() && range->first + range->second == (range + 1)->first) {
            range->second += (range + 1)->second;
            range = free.erase(range + 1) - 1;
        }
        if (range != free.begin() && (range - 1)->first + (range - 1)->second == range->first) {
            (range - 1)->second += range->second;
            free.erase(range);
        }
        used -= count;
    }
    std::uint32_t LargestFree() const
    {
        std::uint32_t largest = 0u;
        for (const auto& range : free) largest = (std::max)(largest, range.second);
        return largest;
    }
};

// The pooled buffers, for HairStats::bufferUse.
enum BufferId : std::size_t {
    kBufferClusters, kBufferAggregates, kBufferStrands, kBufferRootBindings, kBufferGuideBindings, kBufferGuideStrandIndices,
    kBufferGuidePointRanges, kBufferPoints, kBufferInstances, kBufferSceneColliders, kBufferColliders, kBufferColliderLists, kBufferFrameState, kBufferSimFrame,
    kBufferCounters, kBufferSimMetrics, kBufferSimGroups, kBufferGuidePoints, kBufferVisibleClusters, kBufferPoolVertices,
    kBufferPoolSegmentIds, kBufferRootCheckList, kBufferRootCheck, kBufferProbe, kBufferPoolColors, kBufferShadeList,
    kBufferVolumes, kBufferVolumeVoxels, kBufferScatterTables, kBufferShadowClusters, kBufferShadowClusterMasks,
    kBufferShadowPoolVertices, kBufferShadowPoolSegmentIds, kBufferRasterItems, kBufferPoolLate, kBufferRasterArgs,
    kBufferClusterSeen, kBufferSimPrevious, kBufferSimScratch, kBufferGuideFrames, kBufferGuideRodRest, kBufferSimTrace, kBufferGuideDebug, kBufferGuideMetric, kBufferGuideRestPoints, kBufferSimGrid, kBufferGridState, kBufferGridAir, kBufferAirWork, kBufferGuideConstraints, kBufferTies,
    kBufferMeshColliders, kBufferMeshVertices, kBufferMeshTriangles, kBufferMeshSkinned, kBufferMeshFields, kBufferMeshScratchA, kBufferMeshScratchB,
    kBufferContacts, kBufferContactLoad, kBufferContactHeads, kBufferContactNodes, kBufferGuideContactRadii, kBufferCoverPins,
    kBufferSplitThreads, kBufferSplitThreads3, kBufferSplitGroups, kBufferSplitRounds, kBufferSplitArgs0, kBufferSplitArgs1, kBufferSplitLists,
    kBufferSimOrder,
    kBufferCount
};

std::string LowerExtension(const std::filesystem::path& path)
{
    std::string extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

// Step S7: the rig of a groom read from a file: the request's, else the file's sidecar (<file>.rig.json) when there is one.
bool ApplyRig(const HairGroomRequest& request, const std::filesystem::path& path, GroomSource& source, std::string& error)
{
    if (!request.rig.empty()) return ReadGroomRig(request.rig, source, &error);
    const std::filesystem::path sidecar = GroomRigSidecarPath(path);
    std::error_code ignored;
    if (!std::filesystem::exists(sidecar, ignored)) return true;
    spdlog::info("Hair: the rig of '{}' from '{}'", path.string(), sidecar.string());
    return LoadGroomRigFile(sidecar, source, &error);
}

// Yuksel .hair files are Z-up and in their own units: onto +Y up (as the USD importer rotates Z-up stages) and metres,
// then to where the caller wants the file's origin.
void ConvertHairFileUnits(GroomSource& source, float unitScale, bool zUp, Float3 offset)
{
    for (auto& position : source.positions) {
        if (zUp) position = { position.x, position.z, -position.y };
        position = position * unitScale + offset;
    }
    for (auto& width : source.widths) width *= unitScale;
}

// Step S8a: a file groom turned about +Y by degrees (+x toward -z), about the origin.
void YawGroom(GroomSource& source, float degrees)
{
    if (degrees == 0.0f) return;
    const float radians = degrees * 3.14159265358979f / 180.0f;
    const float c = std::cos(radians), s = std::sin(radians);
    for (auto& p : source.positions) p = { c * p.x + s * p.z, p.y, -s * p.x + c * p.z };
}

std::shared_ptr<org::Buffer> MakeBuffer(std::uint32_t rows, std::size_t stride, bool unorderedAccess, const char* name)
{
    auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(rows, static_cast<std::uint32_t>(stride), unorderedAccess);
    // Persistent contents: uploaded once, or written in one frame and read in later ones.
    buffer->SetAllowAlias(false);
    buffer->Materialize();
    buffer->SetName(name);
    return buffer;
}

void UploadRows(const HairUpload& upload, const std::shared_ptr<org::Buffer>& buffer, std::size_t firstRow, const void* rows,
    std::size_t rowCount, std::size_t stride)
{
    const auto* bytes = static_cast<const std::byte*>(rows);
    const std::size_t total = rowCount * stride;
    for (std::size_t done = 0u; done < total;) {
        const std::size_t chunk = (std::min)(kUploadChunkBytes, total - done);
        upload(buffer, firstRow * stride + done, bytes + done, chunk);
        done += chunk;
    }
}

XMVECTOR Load(const Float3& value) { return XMVectorSet(value.x, value.y, value.z, 0.0f); }

Float3 Store(FXMVECTOR value) { return { XMVectorGetX(value), XMVectorGetY(value), XMVectorGetZ(value) }; }

// hairRootFrame.hlsli's HairMakeRootFrame.
HairRootFrame MakeRootFrame(const HairRootBinding& binding, CXMMATRIX skin, CXMMATRIX model, std::uint64_t frameNumber)
{
    HairRootFrame frame{};
    frame.position = Store(XMVector3Transform(XMVector3Transform(Load(binding.restPosition), skin), model));
    frame.writtenFrame = static_cast<std::uint32_t>(frameNumber);
    frame.normal = Store(XMVector3Normalize(XMVector3TransformNormal(XMVector3TransformNormal(Load(binding.restNormal), skin), model)));
    frame.tangent = Store(XMVector3Normalize(XMVector3TransformNormal(XMVector3TransformNormal(Load(binding.restTangent), skin), model)));
    return frame;
}

// hairRootFrame.hlsli's HairLoadRootSkin, over a palette of skin matrices. `palette` holds the attach bone alone in Bone mode.
XMMATRIX RootSkin(HairAttachMode mode, const HairRootBinding& binding, const std::vector<XMFLOAT4X4>& palette)
{
    if (mode == HairAttachMode::Bone) {
        return palette.empty() ? XMMatrixIdentity() : XMLoadFloat4x4(&palette.front());
    }
    XMMATRIX sum = XMMatrixSet(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    float weightSum = 0.0f;
    for (std::uint32_t i = 0u; i < 4u; ++i) {
        const float weight = binding.weights[i];
        if (weight > 0.0f && binding.joints[i] < palette.size()) {
            sum += XMLoadFloat4x4(&palette[binding.joints[i]]) * weight;
            weightSum += weight;
        }
    }
    return weightSum > 1.0e-8f ? sum * (1.0f / weightSum) : XMMatrixIdentity();
}

float Distance(const Float3& a, const Float3& b) { return Length(a - b); }

// Simulation LOD: an instance that is not simulated starts when its coverage asks for at least this level, and the
// level of one that is sets off toward what its coverage asks for only once that is this far away (it then goes all
// the way). Together they keep a groom at a steady distance from flickering between states.
constexpr float kSimLevelStart = 0.25f;
constexpr float kSimLevelDeadband = 0.02f;

// The simulation level a coverage asks for, for a groom of `levels` guide levels (HairSimSettings).
float SimLevelForCoverage(const HairSimSettings& sim, float coverage, float levels)
{
    if (levels <= 0.0f || !(coverage > sim.lodOffCoverage)) return 0.0f;
    if (coverage >= sim.lodFullCoverage) return levels;
    if (coverage >= sim.lodLevel0Coverage) {
        return 1.0f + (levels - 1.0f) * std::log(coverage / sim.lodLevel0Coverage) / std::log(sim.lodFullCoverage / sim.lodLevel0Coverage);
    }
    return std::log(coverage / sim.lodOffCoverage) / std::log(sim.lodLevel0Coverage / sim.lodOffCoverage);
}

// The select pass's frustum test grows a cluster's sphere by HAIR_CULL_RADIUS_MARGIN. The CPU's test of an instance's
// sphere, which decides whether the instance is simulated, grows it by this instead: the camera and the bones the CPU
// sees can be a frame from the ones the frame draws with, and an instance has to be simulated before a strand of it is
// drawn.
constexpr float kSimViewRadiusMargin = 0.5f;

// Stage 4 M2: whether an instance of this tier has a local air field (hair.medium airflow, with the physical drag; the near tier).
bool AirFieldWanted(const HairSimSettings& sim, std::uint32_t tier)
{
    return sim.airflow && sim.dragModel == HairDragModel::Physical && (!sim.tiers || tier == HAIR_SIM_TIER_NEAR);
}

// Step S16d: the team kernel's thread groups the GPU holds at once. The kernel's footprint (128 threads at 255 registers, 31 KiB of group
// memory) gives 2 groups an SM (64 Ki registers an SM; S16a), times the SMs: D3D12's TotalLaneCount over 128 lanes an SM (NVIDIA since Ampere;
// 36 SMs, 72 groups, on the GB206 measured in S16c). 64 when the device does not say (not D3D12).
std::uint32_t DeviceTeamResidentGroups()
{
    if (ID3D12Device* device = rhi::dx12::get_device(br::extensions::GetRenderDevice())) {
        D3D12_FEATURE_DATA_D3D12_OPTIONS1 options{};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options, sizeof(options))) && options.TotalLaneCount >= 128u) {
            return 2u * (options.TotalLaneCount / 128u);
        }
    }
    return 64u;
}

// Step S9: the crowd tier an instance's coverage and distance ask for (HAIR_SIM_TIER_*), with hysteresis about the tier it is
// in: it crosses a boundary only once it is tierHysteresis (a share) past it. `start`: an instance that starts now takes the
// boundaries as they are. Coverage not known (no matrices, roots on their own joints): near. A rig is never far.
std::uint32_t TierFor(const HairSimSettings& sim, std::uint32_t tier, float coverage, float distance, bool rig, bool start)
{
    if (!sim.tiers || sim.solver == HairSolver::Fast || !(coverage > 0.0f)) return HAIR_SIM_TIER_NEAR;
    const float up = start ? 1.0f : 1.0f + sim.tierHysteresis;
    const float down = start ? 1.0f : 1.0f - sim.tierHysteresis;
    const auto above = [&](float threshold, bool now) { return coverage >= threshold * (now ? down : up); };
    std::uint32_t wanted = above(sim.tierNearCoverage, tier == HAIR_SIM_TIER_NEAR) ? HAIR_SIM_TIER_NEAR
        : above(sim.tierFarCoverage, tier != HAIR_SIM_TIER_FAR) ? HAIR_SIM_TIER_MID : HAIR_SIM_TIER_FAR;
    if (sim.tierFarDistance > 0.0f && distance > sim.tierFarDistance * (tier == HAIR_SIM_TIER_FAR ? down : up)) wanted = HAIR_SIM_TIER_FAR;
    if (rig && wanted == HAIR_SIM_TIER_FAR) wanted = HAIR_SIM_TIER_MID;
    return wanted;
}
// OnScreenExtent of a sphere that the view is inside of, or that reaches behind it.
constexpr float kWholeView = 1.0e9f;

// The one place that answers whether a view needs an instance's hair, and how much of it: the size on screen, over the
// view's height, of the part of the sphere (centre and radius in world space) that is inside a view. That is the
// diameter of its projection times the smaller of the shares of its width and of its height that are on screen; a
// sphere wholly in view gives its coverage, as PlanSimLevels computes it. 0: no view shows any of it, by the test the
// select pass gives a cluster (the six view-space planes). Hair is drawn in the main view only, so there is one view
// here; a second one that shows hair is the larger of the two answers.
float OnScreenExtent(const HairFrameInputs& inputs, const Float3& center, float radius)
{
    const HairView& view = inputs.mainView;
    const XMVECTOR viewCenter = XMVector3Transform(XMVectorSetW(Load(center), 1.0f),
        XMLoadFloat4x4(reinterpret_cast<const XMFLOAT4X4*>(view.view.data())));
    for (const auto& plane : view.planes) {
        const float distance = plane[0] * XMVectorGetX(viewCenter) + plane[1] * XMVectorGetY(viewCenter) +
            plane[2] * XMVectorGetZ(viewCenter) + plane[3];
        if (distance < -radius) return 0.0f;
    }
    const float depth = -XMVectorGetZ(viewCenter);
    if (depth <= radius) return kWholeView;
    // The projection's interval on each screen axis, in units of half the view: the share of it inside [-1, 1].
    const auto share = [&](float viewCoordinate, float projectionScale) {
        const float middle = viewCoordinate * projectionScale / depth;
        const float half = radius * projectionScale / depth;
        return half > 0.0f ? std::clamp(((std::min)(middle + half, 1.0f) - (std::max)(middle - half, -1.0f)) / (2.0f * half), 0.0f, 1.0f) : 0.0f;
    };
    const float visible =
        (std::min)(share(XMVectorGetX(viewCenter), view.projectionScaleX), share(XMVectorGetY(viewCenter), view.projectionScaleY));
    // A sphere the planes let through has some of it on screen, however little.
    return (std::max)(radius * view.projectionScaleY / depth * visible, 1.0e-6f);
}

// Copies bytes out of a paged buffer image. False when the range is not in the image.
bool ReadImage(const org::services::BufferImage& image, std::size_t offset, void* out, std::size_t byteCount)
{
    if (offset > image.ByteSize() || byteCount > image.ByteSize() - offset) return false;
    constexpr std::size_t pageBytes = org::services::BufferImage::PageBytes;
    auto* destination = static_cast<std::byte*>(out);
    while (byteCount != 0u) {
        const std::size_t pageIndex = offset / pageBytes;
        const std::size_t inPage = offset % pageBytes;
        const std::size_t count = (std::min)(byteCount, pageBytes - inPage);
        const auto& pages = image.Pages();
        const auto* page = pageIndex < pages.size() ? pages[pageIndex].get() : nullptr;
        if (page && page->size() >= inPage + count) {
            std::memcpy(destination, page->data() + inPage, count);
        } else {
            std::memset(destination, 0, count); // the image is zero where nothing was written
        }
        destination += count;
        offset += count;
        byteCount -= count;
    }
    return true;
}

// The model and previous model matrix of a PerObjectCB row, which begins with them.
struct ObjectMatrices {
    XMFLOAT4X4 model;
    XMFLOAT4X4 previousModel;
};

// Writes RGBA8 or BGRA8 rows, top row first, as a 32-bit top-down .bmp. False when the file cannot be written.
bool WriteBmp(const std::filesystem::path& path, const std::byte* pixels, std::uint32_t rowPitch, std::uint32_t width,
    std::uint32_t height, bool rgba)
{
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    const std::uint32_t imageBytes = width * height * 4u;
    const std::uint32_t headerBytes = 14u + 40u;
    std::vector<std::uint8_t> header(headerBytes, 0u);
    const auto put32 = [&header](std::size_t at, std::uint32_t value) { std::memcpy(header.data() + at, &value, sizeof(value)); };
    const auto put16 = [&header](std::size_t at, std::uint16_t value) { std::memcpy(header.data() + at, &value, sizeof(value)); };
    header[0] = 'B';
    header[1] = 'M';
    put32(2u, headerBytes + imageBytes);
    put32(10u, headerBytes);
    put32(14u, 40u);
    put32(18u, width);
    put32(22u, static_cast<std::uint32_t>(-static_cast<std::int32_t>(height))); // negative: rows run top to bottom
    put16(26u, 1u);
    put16(28u, 32u);
    put32(34u, imageBytes);
    file.write(reinterpret_cast<const char*>(header.data()), headerBytes);
    std::vector<std::uint8_t> row(static_cast<std::size_t>(width) * 4u);
    for (std::uint32_t y = 0u; y < height; ++y) {
        std::memcpy(row.data(), pixels + static_cast<std::size_t>(y) * rowPitch, row.size());
        for (std::uint32_t x = 0u; x < width; ++x) {
            if (rgba) std::swap(row[x * 4u], row[x * 4u + 2u]); // the file is BGRA
            row[x * 4u + 3u] = 255u;
        }
        file.write(reinterpret_cast<const char*>(row.data()), row.size());
    }
    return static_cast<bool>(file);
}

const char* ModeName(HairAttachMode mode)
{
    switch (mode) {
    case HairAttachMode::Bone: return "bone";
    case HairAttachMode::PerRoot: return "per-root skin";
    default: return "rigid";
    }
}

} // namespace

struct HairRuntime::State {
    mutable std::mutex mutex;
    HairCapacities capacities;
    std::vector<Asset> assets;
    std::vector<Instance> instances;
    std::uint32_t usedClusters = 0u;
    std::uint32_t usedStrands = 0u;
    std::uint32_t usedGuides = 0u;
    std::uint32_t usedPoints = 0u;
    std::uint32_t usedGuideRest = 0u;
    std::uint32_t usedTies = 0u; // step S7
    // Step S8a: the mesh colliders' proxy rows (appended, kept until Clear like the assets') and field cells (freed with
    // their collider).
    std::uint32_t usedMeshVertices = 0u;
    std::uint32_t usedMeshTriangles = 0u;
    RowAllocator meshCells;
    RowAllocator coverRows; // step S11e: Hair.CoverPins
    // Step S11d: the mesh fields (a row of Hair.MeshColliders each; null rows are free), the scene's colliders, the entities
    // colliders follow (a Hair.SimPrevious row each, after the instances'), and what the collider buffers hold.
    std::vector<std::shared_ptr<MeshField>> fields;
    std::vector<SceneCollider> sceneColliders;
    std::vector<ColliderEntity> colliderEntities;
    std::vector<HairSceneColliderGPU> uploadedDefinitions;
    std::uint64_t collidersDropped = 0u;
    std::uint32_t colliderRows = 0u;
    std::uint32_t instanceStrands = 0u; // strands summed over instances
    std::uint64_t generation = 0u; // bumped by Clear: readbacks asked for before it are dropped

    // Guide state, lent to instances (HairGuideRowStats says by what rules).
    RowAllocator guideRows;
    // Stage 4 M2: the collective grids' cells, held by instances from frame to frame (step S5 lent them anew each frame): the
    // first HairCapacities::airCells for grids that may hold a local air field (Hair.AirWork covers them), the rest for others
    // (which take the first part too when the rest is full).
    RowAllocator gridBlocksAir;
    RowAllocator gridBlocksRest;
    void ReleaseGridBlock(Instance& instance)
    {
        if (instance.gridBlockBase == HAIR_INVALID_INDEX) return;
        if (instance.gridBlockAir || instance.gridBlockBase < gridBlocksAir.capacity) {
            gridBlocksAir.Free(instance.gridBlockBase, instance.gridBlockCells);
        } else {
            gridBlocksRest.Free(instance.gridBlockBase - gridBlocksAir.capacity, instance.gridBlockCells);
        }
        instance.gridBlockBase = HAIR_INVALID_INDEX;
        instance.gridBlockCells = 0u;
        instance.gridBlockAir = false;
    }
    void ResetGridBlocks()
    {
        const std::uint32_t air = (std::min)(capacities.airCells, capacities.gridCells);
        gridBlocksAir.Reset(air);
        gridBlocksRest.Reset(capacities.gridCells - air);
        contactBlocks.Reset(capacities.contactRows); // step S10b
    }
    // Step S10b: the guide contacts' rows, held by instances from frame to frame.
    RowAllocator contactBlocks;
    void ReleaseContactBlock(Instance& instance)
    {
        if (instance.contactBlockBase == HAIR_INVALID_INDEX) return;
        contactBlocks.Free(instance.contactBlockBase, instance.contactBlockRows);
        instance.contactBlockBase = HAIR_INVALID_INDEX;
        instance.contactBlockRows = 0u;
    }
    HairGuideRowStats guideStats; // the running counts; Stats fills in the rest
    double guideClock = 0.0;      // simulated seconds, never reset: when an instance was last simulated
    std::array<HairBufferUse, kBufferCount> bufferUse;
    std::uint32_t lastSimGroups = 0u;
    std::uint32_t deviceResidentGroups = 0u; // step S16d: DeviceTeamResidentGroups(), once asked
    std::uint32_t teamResidentGroups = 0u;   // ... and the frame's (HairSimSettings::teamResidentGroups when set)
    // The collective grid (step S5): simulated seconds since it last acted (at most 0.1 s).
    double gridPendingSeconds = 0.0;
    // Step S9: the controls of the frame before: when they change, every sleeping guide wakes.
    HairSimSettings sleepReference;
    std::uint32_t lastRootChecks = 0u;

    std::shared_ptr<HairGpuBuffers> buffers;
    std::uint64_t bufferBytes = 0u;
    HairFramePlan plan;
    // The instances the visible-cluster list on the GPU was selected for. A frozen LOD keeps the list while they match.
    std::vector<HairInstanceDispatch> selectedInstances;
    bool selectionValid = false;
    HairLodSettings lod;
    HairRenderSettings render;
    std::uint32_t rasterCulledFrames = 0u; // consecutive frames the culled rasterizer has drawn
    float lastRasterWidthPixels = 0.0f;
    HairVolumeSettings volume;
    HairVolumeStats volumeStats;
    std::vector<HairVolumeGPU> uploadedVolumes; // what the volume buffer holds
    // Shadow casting (PlanShadows).
    HairShadowSettings shadows;
    HairShadowSettings shadowsDrawn;  // the controls the shadow map's cached pages were drawn with
    HairShadowStats shadowStats;
    std::shared_ptr<VirtualShadowInvalidationQueue> shadowQueue;
    std::atomic<std::uint64_t> shadowPassFrame{ kNoFrame }; // the last frame a shadow pass of a live graph was updated in
    std::atomic<float> shadowDynamicRadius{ 0.0f };         // what RequestedDynamicShadowRadius answers
    // What each instance row cast its shadow from in the last frame: the sphere its groom was in and the matrix that
    // put it there. Not the instances' own: hair.clear drops those, and the shadows they left have to be redrawn.
    struct ShadowCaster {
        bool valid = false;
        bool simulated = false;
        Float3 center{};
        float radius = 0.0f;
        XMFLOAT4X4 toWorld{};
    };
    std::vector<ShadowCaster> shadowCasters;
    std::vector<std::pair<HairBsdfMaterial, HairScatterTable>> scatterCache; // the last tables made, by material
    // The reactive mask this runtime gave the upscaler (Extensions/UpscalerReactiveMask.h), or null.
    std::shared_ptr<org::PixelBuffer> registeredReactiveMask;
    HairDebugView debugView = HairDebugView::Off;
    HairGuideDebugSettings guideDebug;
    br::render::SceneMutationSubscription sceneHook;

    std::uint64_t lastFrame = kNoFrame;
    std::uint64_t frames = 0u;
    std::uint64_t evaluateDispatches = 0u;
    std::uint64_t assetBytesUploaded = 0u;
    std::uint64_t instanceBytesUploaded = 0u;

    bool counterReadbackWanted = false;
    bool continuousCounters = false;
    bool counterReadbackInFlight = false;
    HairGpuCounters gpuCounters;
    std::deque<HairGpuCounters> counterHistory; // continuous counters only, oldest first
    HairDebugCapture debugCapture;
    bool debugCaptureRequested = false; // asked for, not yet taken by the overlay pass
    HairDebugCapture probe;
    bool probeRequested = false; // asked for, not yet planned by UpdateFrame
    struct DumpRequest {
        std::string buffer;
        std::string path;
        std::uint32_t rows = 0u;
    };
    std::vector<DumpRequest> dumpRequests; // asked for, not yet read back
    // The simulation trace (SetSimTrace): its mode and speed for HairSimFrameGPU, and a header to upload.
    std::uint32_t traceMode = HAIR_SIM_TRACE_MODE_OFF;
    float traceSpeed = 0.0f;
    bool traceHeaderPending = false;
    std::array<std::uint32_t, 8u> traceHeader{}; // the header's first two rows (the meta rows are the shader's)
    std::uint32_t dumpsInFlight = 0u;
    std::uint32_t dumpsWritten = 0u;
    std::uint32_t dumpsFailed = 0u;

    HairSelfCheckStatus selfCheck;
    bool selfCheckInFlight = false;
    std::uint64_t selfCheckFrame = kNoFrame; // the last frame a check was asked for

    HairSimSettings sim;
    double simAccumulator = 0.0; // frame time not yet simulated
    HairSimStatus simStatus;     // the counters; its settings and metrics are filled when asked for
    bool simReadbackWanted = false;
    bool simReadbackInFlight = false;
    // Step S15a: the split kernels' rounds read back (the last 8 frames', most parts a guide took), and a read-back in flight.
    std::array<std::uint32_t, 8> splitPartsHistory{};
    std::uint32_t splitPartsCursor = 0u;
    bool splitReadbackInFlight = false;
    void RequestSplitReadback(const std::shared_ptr<State>& self);

    void ResolvePendingInstances(Scene& scene);
    void CreateBuffers();
    void EnsureVisibilityTarget(std::uint32_t width, std::uint32_t height, bool layered);
    void UploadAsset(Asset& asset, const HairUpload& upload);
    void RequestCounterReadback(const std::shared_ptr<State>& self, const HairFrameInputs& inputs, bool selected);
    void RequestSelfCheck(const std::shared_ptr<State>& self, std::uint64_t frameNumber, std::vector<ExpectedRoot> expected);
    void RequestProbe(const std::shared_ptr<State>& self);
    void RequestSimMetricsReadback(const std::shared_ptr<State>& self, std::uint64_t frameNumber);
    void RequestDumps(const std::shared_ptr<State>& self, std::uint64_t frameNumber);
    // The buffer DumpBuffer calls `name`, with its row size; null for an unknown name or before the buffers exist.
    org::Buffer* DumpTarget(const std::string& name, std::size_t& stride) const;
    HairSimStatus DescribeSim();
    std::uint32_t PlanSimSteps(float deltaSeconds);
    float TrackPublication(const HairFrameInputs& inputs, float frameSeconds);
    void PlanSimLevels(const HairFrameInputs& inputs, float simulatedSeconds);
    void PlanColliders(const HairFrameInputs& inputs, const HairUpload& upload, HairFramePlan& plan, bool simulating);
    std::uint32_t ColliderEntityRow(std::uint64_t sceneID, std::uint64_t frameNumber);
    void PlanVolumes(const HairFrameInputs& inputs, const HairUpload& upload, HairFramePlan& plan);
    void PlanShadows(const HairFrameInputs& inputs, HairFramePlan& plan, std::uint64_t planClusters, std::uint64_t planPoints);
    std::uint32_t GuideRowBudget() const
    {
        return sim.guidePointBudget != 0u ? (std::min)(sim.guidePointBudget, guideRows.capacity) : guideRows.capacity;
    }
    bool AcquireGuideRows(Instance& instance, bool inView);
    void ReleaseGuideRows(Instance& instance);
    void EvictGuideRows(Instance& instance, bool byAge);
    Instance* PickGuideRowVictim(bool includeInView, std::uint64_t* evictableRows = nullptr);
    void Use(BufferId id, std::uint64_t rows)
    {
        bufferUse[id].usedRows = rows;
        bufferUse[id].highWaterRows = (std::max)(bufferUse[id].highWaterRows, rows);
    }
    void RefreshBufferUse();
};

// Gives an instance its guide rows, if it has none: free ones, within the budget. An instance in view may take them from
// instances that are not, the smallest on screen first. False when there are none to be had; nothing is evicted in vain.
bool HairRuntime::State::AcquireGuideRows(Instance& instance, bool inView)
{
    if (instance.guideRowBase != HAIR_INVALID_INDEX) return true;
    const std::uint32_t rows = assets[instance.info.asset].guidePointCount;
    const std::uint32_t budget = GuideRowBudget();
    if (rows > budget) return false;
    const auto take = [&] {
        if (guideRows.used > budget - rows) return false;
        const auto base = guideRows.Allocate(rows);
        if (!base) return false;
        instance.guideRowBase = *base;
        instance.guideRowCount = rows;
        // New rows hold nothing of this instance: its next simulated frame starts every guide again, also when it was
        // simulated in the frame before and lost its rows in this one.
        instance.simulatedFrame = kNoFrame;
        ++guideStats.allocations;
        return true;
    };
    if (take()) return true;
    if (!inView) return false;
    std::uint64_t evictable = 0u;
    PickGuideRowVictim(false, &evictable);
    if (guideRows.used - evictable > budget - rows) return false;
    while (Instance* victim = PickGuideRowVictim(false)) {
        EvictGuideRows(*victim, false);
        if (take()) return true;
    }
    return false; // fragmentation: the rows were there, in pieces
}

// Gives an instance's rows back when nothing is lost by it: no shape is kept in them.
void HairRuntime::State::ReleaseGuideRows(Instance& instance)
{
    instance.simStateValid = false;
    if (instance.guideRowBase == HAIR_INVALID_INDEX) return;
    guideRows.Free(instance.guideRowBase, instance.guideRowCount);
    instance.guideRowBase = HAIR_INVALID_INDEX;
    instance.guideRowCount = 0u;
    ++guideStats.releases;
}

// Takes an instance's rows back with what they hold: its kept shape, or the simulation it was running.
void HairRuntime::State::EvictGuideRows(Instance& instance, bool byAge)
{
    if (instance.guideRowBase == HAIR_INVALID_INDEX) return;
    guideRows.Free(instance.guideRowBase, instance.guideRowCount);
    instance.guideRowBase = HAIR_INVALID_INDEX;
    instance.guideRowCount = 0u;
    instance.simActive = false;
    instance.simStateValid = false;
    instance.simEvicted = true;
    ++guideStats.evictions;
    ++(byAge ? guideStats.evictionsByAge : guideStats.evictionsForRows);
}

// The holder of guide rows to take them from next: of the instances no view shows, the one that would be smallest on
// screen (its coverage), whether it keeps a shape or is being simulated out of view; one whose entity is not drawn
// before any. Else, when asked, the smallest instance in view. `evictableRows` gets the rows of every holder out of view.
//
// Smallest first, and not the one simulated longest ago: with more grooms near enough to simulate than there are rows
// for, a camera that turns in place comes to them in turn, and the one simulated longest ago is the one it shows next.
// Every entry is then a start from the rigid pose, each of which is simulated for lodSettleSeconds out of view, and
// those starts evict each other. By size the same turn keeps the shapes of the large grooms and takes the small ones'.
Instance* HairRuntime::State::PickGuideRowVictim(bool includeInView, std::uint64_t* evictableRows)
{
    Instance* best = nullptr;
    bool bestInView = false;
    float bestCoverage = 0.0f;
    for (auto& instance : instances) {
        if (instance.guideRowBase == HAIR_INVALID_INDEX) continue;
        const bool inView = instance.simPlanned && instance.simInView;
        if (!inView && evictableRows) *evictableRows += instance.guideRowCount;
        if (inView && !includeInView) continue;
        const float coverage = instance.simPlanned ? instance.simCoverage : -1.0f;
        if (!best || (bestInView && !inView) || (bestInView == inView && coverage < bestCoverage)) {
            best = &instance;
            bestInView = inView;
            bestCoverage = coverage;
        }
    }
    return best;
}

void HairRuntime::State::RefreshBufferUse()
{
    const auto instanceCount = static_cast<std::uint64_t>(instances.size());
    Use(kBufferClusters, usedClusters);
    Use(kBufferAggregates, usedClusters);
    Use(kBufferStrands, usedStrands);
    Use(kBufferRootBindings, usedStrands);
    Use(kBufferGuideBindings, usedGuides);
    Use(kBufferGuideStrandIndices, usedGuides);
    Use(kBufferGuidePointRanges, usedGuides);
    Use(kBufferPoints, usedPoints);
    Use(kBufferGuideRodRest, usedGuideRest);
    Use(kBufferGuideRestPoints, usedGuideRest);
    Use(kBufferGuideConstraints, usedGuides);
    Use(kBufferTies, usedTies);
    Use(kBufferMeshVertices, usedMeshVertices);
    Use(kBufferMeshTriangles, usedMeshTriangles);
    Use(kBufferMeshSkinned, 2u * static_cast<std::uint64_t>(usedMeshVertices));
    bufferUse[kBufferMeshFields].usedRows = meshCells.used;
    bufferUse[kBufferMeshFields].highWaterRows = meshCells.highWater;
    std::uint64_t meshColliderRows = 0u;
    std::uint64_t meshScratch = 0u;
    for (const auto& field : fields) {
        if (!field) continue;
        ++meshColliderRows;
        meshScratch = (std::max)(meshScratch, static_cast<std::uint64_t>(field->slotCells));
    }
    Use(kBufferMeshColliders, meshColliderRows);
    Use(kBufferMeshScratchA, meshScratch);
    Use(kBufferMeshScratchB, meshScratch);
    Use(kBufferGuideDebug, debugView == HairDebugView::Guides ? usedGuides : 0u);
    Use(kBufferGuideMetric, debugView == HairDebugView::Guides ? usedGuides : 0u);
    Use(kBufferInstances, instanceCount);
    Use(kBufferSceneColliders, colliderRows); // step S11d
    Use(kBufferColliders, colliderRows);
    Use(kBufferColliderLists, instanceCount * HAIR_MAX_COLLIDERS_PER_INSTANCE);
    bufferUse[kBufferCoverPins].usedRows = coverRows.used; // step S11e
    bufferUse[kBufferCoverPins].highWaterRows = coverRows.highWater;
    Use(kBufferSimMetrics, sim.enabled ? instanceCount * HAIR_SIM_METRIC_COUNT : 0u);
    Use(kBufferSimPrevious, sim.enabled ? instanceCount + colliderEntities.size() : 0u);
    Use(kBufferFrameState, 1u);
    Use(kBufferSimFrame, 1u);
    Use(kBufferCounters, HAIR_COUNTER_COUNT);
    Use(kBufferSimGroups, lastSimGroups);
    Use(kBufferRootCheckList, lastRootChecks);
    Use(kBufferRootCheck, lastRootChecks);
    Use(kBufferVolumes, uploadedVolumes.size());
    Use(kBufferVolumeVoxels, volumeStats.voxels);
    std::uint64_t scatterRows = 0u;
    for (const auto& instance : instances) scatterRows += instance.scatterValid ? HAIR_SCATTER_TABLE_ROWS : 0u;
    Use(kBufferScatterTables, scatterRows);
    bufferUse[kBufferGuidePoints].usedRows = guideRows.used;
    bufferUse[kBufferGuidePoints].highWaterRows = guideRows.highWater;
    // Hair.SimScratch is lent per frame (step S9): UpdateFrame sets its use.
    bufferUse[kBufferGuideFrames].usedRows = sim.solver != HairSolver::Fast ? 2u * guideRows.used : 0u;
    bufferUse[kBufferGuideFrames].highWaterRows = 2u * guideRows.highWater;
    // The visible-cluster list and the strand pool are filled on the GPU: the counter readback sets theirs. The probe
    // buffer's is set when a probe is written.
}

HairRuntime::HairRuntime(HairCapacities capacities)
    : m_state(std::make_shared<State>())
{
    m_state->capacities = capacities;
    // For A/B runs of tools that do not name a rasterizer: BR_HAIR_RASTER=direct starts with the direct one.
    if (const char* raster = std::getenv("BR_HAIR_RASTER")) {
        if (std::string_view(raster) == "direct") m_state->render.raster = HairRasterMode::Direct;
        if (std::string_view(raster) == "culled") m_state->render.raster = HairRasterMode::Culled;
    }
    // Likewise for the solver: BR_HAIR_SOLVER=fast starts with the fast solver (scenarios that do not name one; step S17c: "current",
    // its name before, too).
    if (const char* solver = std::getenv("BR_HAIR_SOLVER")) {
        if (std::string_view(solver) == "fast" || std::string_view(solver) == "current") m_state->sim.solver = HairSolver::Fast;
        if (std::string_view(solver) == "rod") m_state->sim.solver = HairSolver::Rod;
        if (std::string_view(solver) == "cosserat") m_state->sim.solver = HairSolver::Cosserat;
    }
    // The cosserat solver's sweeps and settings likewise (for sweeps over runs of scenarios that do not name them).
    if (const char* value = std::getenv("BR_HAIR_COSSERAT_ITERATIONS")) {
        m_state->sim.cosseratIterations = static_cast<std::uint32_t>(std::clamp(std::atoi(value), 1, 64));
    }
    if (const char* value = std::getenv("BR_HAIR_COSSERAT_STRETCH_RATIO")) {
        m_state->sim.cosseratStretchRatio = (std::max)(static_cast<float>(std::atof(value)), 1.0e-4f);
    }
    if (const char* value = std::getenv("BR_HAIR_COSSERAT_STRETCH_PASSES")) {
        m_state->sim.cosseratStretchPasses = static_cast<std::uint32_t>(std::clamp(std::atoi(value), 0, 3));
    }
    if (const char* value = std::getenv("BR_HAIR_COSSERAT_SAG_FREE")) m_state->sim.cosseratSagFree = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_COSSERAT_FUSED")) m_state->sim.cosseratFused = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_COSSERAT_SHAPE_COMPLIANCE")) {
        m_state->sim.cosseratShapeCompliance = (std::max)(static_cast<float>(std::atof(value)), 0.0f);
    }
    if (const char* compliance = std::getenv("BR_HAIR_ROD_BEND_COMPLIANCE")) {
        m_state->sim.rodBendCompliance = (std::max)(static_cast<float>(std::atof(compliance)), 0.0f);
    }
    if (const char* value = std::getenv("BR_HAIR_ROD_STICK")) m_state->sim.rodStick = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_PGI")) m_state->sim.pgi = std::atoi(value) != 0; // step S8b
    // Step S9: BR_HAIR_TIERS=0 starts with every instance in the near tier, BR_HAIR_SLEEP=0 with no guide sleeping.
    if (const char* value = std::getenv("BR_HAIR_PGI_FAST")) m_state->sim.pgiFast = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_TIERS")) m_state->sim.tiers = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_SLEEP")) m_state->sim.sleepSpeed = std::atoi(value) != 0 ? m_state->sim.sleepSpeed : 0.0f;
    if (const char* value = std::getenv("BR_HAIR_ROD_FRICTION_SOLVE")) m_state->sim.rodFrictionSolve = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_ROD_GUARDED")) m_state->sim.rodGuarded = std::atoi(value) != 0; // step S10a
    if (const char* value = std::getenv("BR_HAIR_ROD_FIELD_FACES")) m_state->sim.rodFieldFaces = std::atoi(value) != 0; // step S10e
    if (const char* value = std::getenv("BR_HAIR_ROD_GOAL_OUTSIDE")) m_state->sim.rodGoalOutside = std::atoi(value) != 0; // step S12a
    if (const char* value = std::getenv("BR_HAIR_ROD_SEGMENT_CONTACT")) m_state->sim.rodSegmentContact = std::atoi(value) != 0; // step S12c
    if (const char* value = std::getenv("BR_HAIR_ROD_FRAME_VELOCITY")) m_state->sim.rodFrameVelocity = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_ROD_FRAMES_SETTLE")) m_state->sim.rodFramesSettle = std::atoi(value) != 0; // steps S16b/S16c
    if (const char* value = std::getenv("BR_HAIR_ROD_STRETCH_SKIP")) m_state->sim.rodStretchSkip = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_BROAD_CHECK")) m_state->sim.broadCheck = std::atoi(value) != 0; // step S11b
    if (const char* value = std::getenv("BR_HAIR_DISPATCH")) { // step S11c
        const std::string_view text(value);
        m_state->sim.dispatch = text == "ranks" ? HairSimDispatch::Ranks : text == "team" ? HairSimDispatch::Team :
            text == "split" ? HairSimDispatch::Split : HairSimDispatch::Inline;
    }
    if (const char* value = std::getenv("BR_HAIR_SPLIT_ROUNDS")) m_state->sim.splitRounds = static_cast<std::uint32_t>(std::atoi(value)); // step S15a
    if (const char* value = std::getenv("BR_HAIR_SPLIT_ADAPTIVE")) m_state->sim.splitAdaptive = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_ASYNC")) m_state->sim.asyncQueue = std::atoi(value) != 0; // step S14a
    if (const char* value = std::getenv("BR_HAIR_GUIDE_CONTACTS")) m_state->sim.guideContacts = std::atoi(value) != 0; // step S10b
    if (const char* value = std::getenv("BR_HAIR_TEAM_COOPERATIVE")) m_state->sim.teamCooperative = static_cast<std::uint32_t>(std::atoi(value)); // step S12d
    if (const char* value = std::getenv("BR_HAIR_TEAM_SORT")) m_state->sim.teamSort = std::atoi(value) != 0;
    if (const char* value = std::getenv("BR_HAIR_TEAM_COSTLY")) m_state->sim.teamCostly = static_cast<std::uint32_t>(std::atoi(value));
    if (const char* value = std::getenv("BR_HAIR_TEAM_PARALLEL")) m_state->sim.teamParallel = static_cast<std::uint32_t>(std::atoi(value)); // step S13b
    if (const char* value = std::getenv("BR_HAIR_TEAM_ORDER")) { // steps S16c/S16d
        m_state->sim.teamOrder = std::string_view(value) == "auto" ? HairTeamOrder::Auto : std::atoi(value) != 0 ? HairTeamOrder::On : HairTeamOrder::Off;
    }
    if (const char* value = std::getenv("BR_HAIR_TEAM_RESIDENT_GROUPS")) m_state->sim.teamResidentGroups = static_cast<std::uint32_t>(std::atoi(value)); // step S16d
    if (const char* value = std::getenv("BR_HAIR_FAST_LANES")) m_state->sim.fastLanes = static_cast<std::uint32_t>(std::atoi(value)); // step S17h
    if (const char* compliance = std::getenv("BR_HAIR_ROD_SHAPE_COMPLIANCE")) {
        m_state->sim.rodShapeCompliance = (std::max)(static_cast<float>(std::atof(compliance)), 0.0f);
    }
    m_state->guideRows.Reset(capacities.guidePoints);
    m_state->meshCells.Reset(capacities.meshFieldCells);
    m_state->coverRows.Reset(capacities.coverGuides);
    m_state->ResetGridBlocks();
}

HairRuntime::~HairRuntime() { Shutdown(); }

void HairRuntime::Initialize(Renderer& renderer)
{
    // The hook runs inside Renderer::Update, where no asynchronous scene update is touching the scene.
    m_state->sceneHook = renderer.AddSceneMutationHook([state = std::weak_ptr<State>(m_state)](Scene& scene) {
        if (const auto locked = state.lock()) {
            std::scoped_lock lock(locked->mutex);
            locked->ResolvePendingInstances(scene);
        }
    });
}

void HairRuntime::Shutdown()
{
    m_state->sceneHook.Reset();
    std::scoped_lock lock(m_state->mutex);
    ++m_state->generation;
    m_state->plan = HairFramePlan{};
    m_state->selectionValid = false;
    m_state->instances.clear();
    m_state->assets.clear();
    if (m_state->registeredReactiveMask) br::render::SetUpscalerReactiveMask(nullptr);
    m_state->registeredReactiveMask.reset();
    m_state->buffers.reset();
}

std::optional<std::uint32_t> HairRuntime::LoadGroom(const HairGroomRequest& request, std::string& error)
{
    Asset asset;
    // Step S8a: the scalp mesh (hair.load scalp): every collision proxy imported from that source, merged.
    std::shared_ptr<MeshFieldMesh> scalp;
    if (!request.scalpSource.empty()) {
        std::vector<Float3> positions;
        std::vector<std::uint32_t> indices;
        std::vector<std::array<std::uint32_t, 4>> joints;
        std::vector<std::array<float, 4>> weights;
        bool skinned = true;
        for (const auto& proxy : br::extensions::FindMeshCollisionProxies(request.scalpSource)) {
            const auto first = static_cast<std::uint32_t>(positions.size());
            for (const auto& p : proxy->positions) positions.push_back({ p[0], p[1], p[2] });
            for (const std::uint32_t index : proxy->indices) indices.push_back(first + index);
            skinned = skinned && proxy->joints.size() == proxy->positions.size();
            for (std::size_t v = 0u; v < proxy->positions.size(); ++v) {
                joints.push_back(v < proxy->joints.size() ? proxy->joints[v] : std::array<std::uint32_t, 4>{});
                weights.push_back(v < proxy->weights.size() ? proxy->weights[v] : std::array<float, 4>{ 1.0f, 0.0f, 0.0f, 0.0f });
            }
        }
        if (indices.empty()) {
            error = "no collision proxy of a source matching '" + request.scalpSource +
                "' (hair.mesh_proxy must name it before the model is loaded, and the model must be loaded)";
            return std::nullopt;
        }
        scalp = std::make_shared<MeshFieldMesh>(MakeMeshFieldMesh(positions, indices,
            skinned ? std::span<const std::array<std::uint32_t, 4>>(joints) : std::span<const std::array<std::uint32_t, 4>>(),
            skinned ? std::span<const std::array<float, 4>>(weights) : std::span<const std::array<float, 4>>()));
    }
    const auto build = [&](GroomSource& source) {
        if (scalp && request.scalpFit) {
            asset.scalpFitted = FitGroomToScalp(source, *scalp, request.scalpCenter, request.scalpShell, &asset.scalpLargestMove);
        }
        ScalpMesh scalpMesh;
        if (scalp && request.scalpBind) scalpMesh = MakeScalpMesh(*scalp);
        return BuildGroom(source, scalp && request.scalpBind ? &scalpMesh : nullptr, request.build, asset.groom, &error);
    };
    if (request.path.empty()) {
        asset.source = "procedural";
        GroomSource source = GenerateProceduralGroom(request.procedural, request.proceduralShape);
        if (!request.rig.empty() && !ReadGroomRig(request.rig, source, &error)) return std::nullopt;
        if (!build(source)) return std::nullopt;
    } else {
        const std::filesystem::path path(request.path);
        const std::string extension = LowerExtension(path);
        const float unitScale = request.unitScale > 0.0f ? request.unitScale : extension == ".hair" ? 0.003f : 0.01f;
        asset.source = request.path;
        if (extension == ".groom") {
            if (!LoadGroomFile(path, asset.groom, &error)) return std::nullopt;
        } else if (extension == ".hair") {
            GroomSource source;
            if (!LoadHairFile(path, source, &error)) return std::nullopt;
            ConvertHairFileUnits(source, unitScale, request.zUp.value_or(true), request.offset);
            YawGroom(source, request.yawDegrees);
            if (!ApplyRig(request, path, source, error)) return std::nullopt;
            if (!build(source)) return std::nullopt;
        } else if (extension == ".abc") {
            AlembicGroomImportSettings settings;
            settings.unitScale = unitScale;
            settings.upAxis = request.zUp.value_or(false) ? GroomUpAxis::Z : GroomUpAxis::Y;
            GroomSource source;
            if (!LoadAlembicGroom(path, settings, source, &error)) return std::nullopt;
            for (auto& position : source.positions) position = position + request.offset;
            YawGroom(source, request.yawDegrees);
            if (!ApplyRig(request, path, source, error)) return std::nullopt;
            if (!build(source)) return std::nullopt;
        } else {
            error = "unknown groom source '" + request.path + "': expected .groom, .hair or .abc";
            return std::nullopt;
        }
    }

    // The physical material asked for replaces the file's (or the build settings').
    if (request.material) asset.groom.material = ClampPhysicalMaterial(*request.material);
    // Step S17e: the fast solver's sag-free rest state, from the rows' stiffness as built (before the rod's stiffening below).
    asset.fastRest = ApplyFastRest(asset.groom, request.rodStiffenScale, asset.fastBend, asset.fastStiffness);
    // Local stiffening (step S4a) for that material.
    if (request.rodStiffen > 0.0f) asset.stiffening = ApplyRodStiffening(asset.groom, request.rodStiffenScale, request.rodStiffen);
    // The rest-state inverse (step S4b), for that material, and the stability check after it.
    if (request.rodInverse) {
        RodInverseSettings settings = request.rodInverseSettings;
        settings.compliances = RodCompliancesOf(asset.groom.material);
        settings.staticFriction = asset.groom.material.staticFriction;
        std::optional<RodStabilitySettings> stability = request.rodStability;
        if (stability) stability->material = asset.groom.material;
        std::vector<RodCollider> colliders = request.rodInverseColliders;
        if (scalp && request.rodInverseMesh) {
            // Step S8a: the scalp mesh as a collider of the inverse, its field built here at rest (groom space), cells of
            // 6 mm at the inverse's scale over the groom's bounds and the contact distance around them.
            const float metres = (std::max)(settings.metresPerUnit, 1.0e-6f);
            const float reach = (settings.contactDistance + settings.margin) / metres + 0.02f / metres;
            auto field = std::make_shared<RodMeshField>();
            field->box = FitMeshFieldBox(Max(scalp->boundsMin, asset.groom.boundsMin), Min(scalp->boundsMax, asset.groom.boundsMax),
                0.006f / metres, reach, 128u);
            field->cells = BuildMeshField(*scalp, scalp->positions, field->box);
            RodCollider collider;
            collider.field = std::move(field);
            colliders.push_back(std::move(collider));
        }
        asset.inverse = ApplyRodInverse(asset.groom, colliders, settings, stability ? &*stability : nullptr);
    } else if (!request.rodRestWalk) {
        // The default rest state (step S4e): the inverse without colliders, stiffened to its bounds.
        RodInverseSettings settings;
        settings.metresPerUnit = request.rodStiffenScale;
        settings.stiffenToBounds = true;
        settings.compliances = RodCompliancesOf(asset.groom.material);
        settings.staticFriction = asset.groom.material.staticFriction;
        asset.inverse = ApplyRodInverse(asset.groom, {}, settings, nullptr);
    }
    // Step S6: what the variation left in the rows (with the rest state's stiffening), and the groom's checksum.
    asset.variation.stats = DescribeGuideVariation(asset.groom);
    asset.variation.checksum = BuiltGroomChecksum(asset.groom);
    const BuiltGroom& groom = asset.groom;
    const auto clusters = static_cast<std::uint32_t>(groom.clusters.size());
    const auto strands = static_cast<std::uint32_t>(groom.strands.size());
    const auto guides = groom.GuideCount();
    const auto points = static_cast<std::uint32_t>(groom.points.size());
    asset.hasSkinBindings = std::ranges::any_of(groom.rootBindings,
        [](const HairRootBinding& binding) { return binding.triangleIndex != HAIR_INVALID_INDEX; });
    // Guides differ in point count: their own rest points' (step S4f), by default their strands' (the cluster's level).
    asset.guidePointRanges.reserve(guides);
    for (std::uint32_t rank = 0u; rank < guides; ++rank) {
        const HairStrandRecord& strand = groom.strands[groom.guideStrandIndices[rank]];
        const HairClusterHeader& cluster = groom.clusters[strand.clusterIndex];
        const std::uint32_t count = groom.guidePointCounts[rank];
        // Its own geometry when its rest points are not its strand's as decoded.
        bool own = count != HairStrandPointCount(cluster.vertexLevel);
        for (std::uint32_t i = 0u; i < count && !own; ++i) {
            own = Length(groom.guideRestPoints[asset.guidePointCount + i] - DecodeHairPointPosition(cluster, groom.points[strand.pointOffset + i])) > 0.0f;
        }
        asset.ownGuides = asset.ownGuides || own;
        asset.guidePointRanges.push_back({ asset.guidePointCount, count });
        asset.guidePointCount += count;
    }
    for (const HairStrandRecord& strand : groom.strands) asset.maxStrandWidth = (std::max)(asset.maxStrandWidth, strand.width);
    const Float3 boundsMiddle = (groom.boundsMin + groom.boundsMax) * 0.5f;
    asset.guideFibre = GuideFibreLengths(groom);
    asset.guideAlignment = GuideFibreAlignments(groom); // stage 4 M3
    asset.guideContactRadius = GuideContactRadii(groom); // step S10b
    {
        // Step S10a: the lock is the N fibres a guide stands for at half packing.
        const GroomPhysicalMaterial& m = groom.material;
        asset.exposure = GroomDragExposure(groom, 2.0f * m.fibreRadius, m.fibreRadius * std::sqrt(2.0f * (std::max)(m.fibreCount, 1.0f)), request.rodStiffenScale);
    }
    if (!asset.guideFibre.empty()) {
        double sum = 0.0;
        for (const float fibre : asset.guideFibre) sum += fibre;
        asset.meanGuideFibre = static_cast<float>(sum / static_cast<double>(asset.guideFibre.size()));
    }
    for (const HairStrandRecord& strand : groom.strands) {
        const HairClusterHeader& cluster = groom.clusters[strand.clusterIndex];
        const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
        Float3 previous = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset]);
        float reach = Distance(previous, boundsMiddle);
        for (std::uint32_t i = 1u; i < count; ++i) {
            const Float3 point = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset + i]);
            reach += Distance(point, previous);
            previous = point;
        }
        asset.gridRadius = (std::max)(asset.gridRadius, reach);
    }
    for (const HairClusterHeader& cluster : groom.clusters) {
        asset.cullRadius = (std::max)(asset.cullRadius, Distance(cluster.boundsCenter, boundsMiddle) + cluster.boundsRadius);
    }
    if (groom.GuideLevelCount() > HAIR_MAX_GUIDE_LEVELS) {
        error = "groom '" + asset.source + "' has " + std::to_string(groom.GuideLevelCount()) + " guide levels; the runtime takes " +
            std::to_string(HAIR_MAX_GUIDE_LEVELS);
        return std::nullopt;
    }
    {
        std::vector<std::pair<float, std::uint32_t>> thresholds; // level a guide is simulated from, its points
        for (std::uint32_t rank = 0u; rank < guides; ++rank) {
            const HairGuideBinding& binding = groom.guideBindings[rank];
            thresholds.emplace_back(binding.level == 0u ? 0.0f : static_cast<float>(binding.level) + binding.randomOffset,
                asset.guidePointRanges[rank].count);
        }
        std::ranges::sort(thresholds);
        std::uint32_t points = 0u;
        for (const auto& [threshold, count] : thresholds) {
            asset.guideThresholds.push_back(threshold);
            asset.guideThresholdPoints.push_back(points += count);
        }
    }

    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    const auto fits = [&](const char* what, std::uint32_t needed, std::uint32_t used, std::uint32_t capacity) {
        if (needed <= capacity - used) return true;
        error = "groom '" + asset.source + "' needs " + std::to_string(needed) + " " + what + " but " + std::to_string(used) +
            " of " + std::to_string(capacity) + " are in use (HairCapacities)";
        return false;
    };
    if (!fits("clusters", clusters, state.usedClusters, state.capacities.clusters) ||
        !fits("strands", strands, state.usedStrands, state.capacities.strands) ||
        !fits("guides", guides, state.usedGuides, state.capacities.guides) ||
        !fits("points", points, state.usedPoints, state.capacities.points) ||
        !fits("guide rest rows", asset.guidePointCount, state.usedGuideRest, state.capacities.guideRest) ||
        !fits("ties", static_cast<std::uint32_t>(groom.ties.size()), state.usedTies, state.capacities.ties)) {
        spdlog::error("Hair: {}", error);
        return std::nullopt;
    }
    asset.clusterBase = state.usedClusters;
    asset.strandBase = state.usedStrands;
    asset.guideBase = state.usedGuides;
    asset.pointBase = state.usedPoints;
    asset.guideRestBase = state.usedGuideRest;
    state.usedGuideRest += asset.guidePointCount;
    asset.tieBase = state.usedTies;
    state.usedTies += static_cast<std::uint32_t>(groom.ties.size());
    asset.rig = !groom.guideConstraints.empty();
    asset.solver = request.solver.value_or(HairSolver::Rod);
    state.usedClusters += clusters;
    state.usedStrands += strands;
    state.usedGuides += guides;
    state.usedPoints += points;
    const auto id = static_cast<std::uint32_t>(state.assets.size());
    spdlog::info("Hair: loaded groom {} from '{}': {} strands, {} clusters, {} guides, {} points{}", id, asset.source, strands,
        clusters, guides, points, asset.hasSkinBindings ? ", with skin bindings" : "");
    state.assets.push_back(std::move(asset));
    return id;
}

GroomPhysicalMaterial HairRuntime::AssetPhysicalMaterial(std::uint32_t asset) const
{
    std::scoped_lock lock(m_state->mutex);
    return asset < m_state->assets.size() ? m_state->assets[asset].groom.material : GroomPhysicalMaterial{};
}

std::array<std::uint32_t, 3> HairRuntime::AssetRig(std::uint32_t asset) const
{
    std::scoped_lock lock(m_state->mutex);
    if (asset >= m_state->assets.size()) return {};
    const BuiltGroom& groom = m_state->assets[asset].groom;
    return { static_cast<std::uint32_t>(groom.ties.size()), static_cast<std::uint32_t>(groom.bundles.size()), groom.GuideCount() };
}

std::array<float, 3> HairRuntime::AssetScalpFit(std::uint32_t asset) const
{
    std::scoped_lock lock(m_state->mutex);
    if (asset >= m_state->assets.size()) return {};
    const Asset& a = m_state->assets[asset];
    return { static_cast<float>(a.scalpFitted), a.scalpLargestMove, a.hasSkinBindings ? 1.0f : 0.0f };
}

GroomExposure HairRuntime::AssetExposure(std::uint32_t asset) const
{
    std::lock_guard lock(m_state->mutex);
    if (asset >= m_state->assets.size()) return {};
    GroomExposure exposure = m_state->assets[asset].exposure;
    exposure.guideExposure.clear();
    return exposure;
}

RodStiffeningStats HairRuntime::AssetRodStiffening(std::uint32_t asset) const
{
    std::scoped_lock lock(m_state->mutex);
    return asset < m_state->assets.size() ? m_state->assets[asset].stiffening : RodStiffeningStats{};
}

FastRestApplyStats HairRuntime::AssetFastRest(std::uint32_t asset) const
{
    std::scoped_lock lock(m_state->mutex);
    return asset < m_state->assets.size() ? m_state->assets[asset].fastRest : FastRestApplyStats{};
}

std::optional<RodInverseApplyStats> HairRuntime::AssetRodInverse(std::uint32_t asset) const
{
    std::scoped_lock lock(m_state->mutex);
    return asset < m_state->assets.size() ? m_state->assets[asset].inverse : std::nullopt;
}

HairRuntime::AssetVariationInfo HairRuntime::AssetVariation(std::uint32_t asset) const
{
    std::scoped_lock lock(m_state->mutex);
    return asset < m_state->assets.size() ? m_state->assets[asset].variation : AssetVariationInfo{};
}

std::optional<std::uint32_t> HairRuntime::AttachGroom(std::uint32_t asset, std::string entityName, std::string boneName,
    const HairMaterial& material, std::string& error)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (asset >= state.assets.size()) {
        error = "no groom asset " + std::to_string(asset);
        return std::nullopt;
    }
    if (entityName.empty()) {
        error = "an instance needs an entity name";
        return std::nullopt;
    }
    // An instance takes nothing but its row: no root frames are stored, and guide state is lent while it is simulated.
    if (state.instances.size() >= state.capacities.instances) {
        error = "all " + std::to_string(state.capacities.instances) + " hair instances are in use (HairCapacities)";
        spdlog::error("Hair: {}", error);
        return std::nullopt;
    }
    Instance instance;
    instance.info.id = static_cast<std::uint32_t>(state.instances.size());
    instance.info.asset = asset;
    instance.info.entity = std::move(entityName);
    instance.info.bone = std::move(boneName);
    instance.info.material = material;
    instance.info.physical = state.assets[asset].groom.material;
    instance.info.solver = state.assets[asset].solver; // step S17b
    instance.info.strands = static_cast<std::uint32_t>(state.assets[asset].groom.strands.size());
    instance.info.guideRows = state.assets[asset].guidePointCount;
    state.instanceStrands += instance.info.strands;
    state.instances.push_back(std::move(instance));
    return state.instances.back().info.id;
}

void HairRuntime::Clear()
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    ++state.generation;
    state.plan = HairFramePlan{};
    state.selectionValid = false;
    state.instances.clear();
    state.assets.clear();
    state.usedClusters = state.usedStrands = state.usedGuides = state.usedPoints = state.instanceStrands = 0u;
    state.usedGuideRest = 0u;
    state.usedTies = 0u;
    state.usedMeshVertices = state.usedMeshTriangles = 0u;
    state.meshCells.Reset(state.capacities.meshFieldCells);
    state.coverRows.Reset(state.capacities.coverGuides); // step S11e
    state.fields.clear(); // step S11d
    state.colliderEntities.clear();
    state.uploadedDefinitions.clear();
    for (auto& collider : state.sceneColliders) {
        collider = SceneCollider{ collider.request };
        if (collider.request.field) collider.field = FindOrMakeField(state.fields, state.capacities.meshFields, collider.request.fieldRequest);
    }
    state.guideRows.Reset(state.capacities.guidePoints);
    state.ResetGridBlocks();
}

void HairRuntime::SetSelfCheck(bool enabled, std::uint32_t rootsPerInstance)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    state.selfCheck = HairSelfCheckStatus{};
    state.selfCheck.enabled = enabled;
    state.selfCheck.rootsPerInstance = enabled ? (std::max)(1u, rootsPerInstance) : 0u;
    for (auto& instance : state.instances) instance.previousSkinFrame = kNoFrame;
}

HairStats HairRuntime::Stats()
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    HairStats stats;
    stats.assets = static_cast<std::uint32_t>(state.assets.size());
    stats.instances = static_cast<std::uint32_t>(state.instances.size());
    HairGuideRowStats& guideRows = stats.guideRows;
    guideRows = state.guideStats;
    guideRows.capacityRows = state.guideRows.capacity;
    guideRows.budgetRows = state.GuideRowBudget();
    guideRows.rowsInUse = state.guideRows.used;
    guideRows.highWaterRows = state.guideRows.highWater;
    guideRows.largestFreeRows = state.guideRows.LargestFree();
    for (const auto& instance : state.instances) {
        stats.attachedInstances += instance.info.state == HairInstanceState::Attached ? 1u : 0u;
        stats.failedInstances += instance.info.state == HairInstanceState::Failed ? 1u : 0u;
        stats.activeInstances += instance.info.active ? 1u : 0u;
        stats.instanceInfo.push_back(instance.info);
        stats.instanceInfo.back().guideRowBase = instance.guideRowBase;
        guideRows.starvedInstances += instance.simStarved ? 1u : 0u;
        guideRows.unsettledInstances += instance.simUnsettled ? 1u : 0u;
        if (instance.guideRowBase == HAIR_INVALID_INDEX) continue;
        ++guideRows.holders;
        if (instance.simActive && instance.simPlanned) {
            ++guideRows.activeHolders;
            guideRows.rowsActive += instance.guideRowCount;
        }
    }
    for (const auto& asset : state.assets) stats.pendingUploadAssets += asset.uploaded ? 0u : 1u;
    stats.clusters = state.usedClusters;
    stats.strands = state.usedStrands;
    stats.guides = state.usedGuides;
    stats.points = state.usedPoints;
    stats.instanceStrands = state.instanceStrands;
    stats.guidePoints = state.guideRows.used;
    stats.capacities = state.capacities;
    stats.buffersCreated = state.buffers != nullptr;
    stats.bufferBytes = state.bufferBytes;
    if (state.buffers) {
        state.RefreshBufferUse();
        stats.bufferUse.assign(state.bufferUse.begin(), state.bufferUse.end());
    }
    stats.assetBytesUploaded = state.assetBytesUploaded;
    stats.instanceBytesUploaded = state.instanceBytesUploaded;
    stats.frames = state.frames;
    stats.evaluateDispatches = state.evaluateDispatches;
    stats.gpuCounters = state.gpuCounters;
    stats.continuousCounters = state.continuousCounters;
    stats.debugCapture = state.debugCapture;
    stats.probe = state.probe;
    stats.dumpsPending = static_cast<std::uint32_t>(state.dumpRequests.size()) + state.dumpsInFlight;
    stats.dumpsWritten = state.dumpsWritten;
    stats.dumpsFailed = state.dumpsFailed;
    stats.gpuCounterHistory.assign(state.counterHistory.begin(), state.counterHistory.end());
    stats.lod = state.lod;
    stats.render = state.render;
    stats.volume = state.volume;
    stats.volumeStats = state.volumeStats;
    stats.shadows = state.shadows;
    stats.shadowStats = state.shadowStats;
    stats.debugView = state.debugView;
    if (state.buffers) {
        stats.visibilityWidth = state.buffers->visibilityWidth;
        stats.rasterCulled = state.rasterCulledFrames != 0u;
        stats.rasterWidthPixels = state.lastRasterWidthPixels;
        stats.visibilityHeight = state.buffers->visibilityHeight;
        const std::uint64_t pixels = static_cast<std::uint64_t>(stats.visibilityWidth) * stats.visibilityHeight;
        const auto target = [&](const std::shared_ptr<org::PixelBuffer>& texture, const char* name, std::uint32_t bytesPerPixel) {
            if (texture) stats.targets.push_back(HairBufferUse{ name, static_cast<std::uint32_t>(pixels * bytesPerPixel), 1u, 1u, 1u });
        };
        target(state.buffers->visibility, "Hair.Visibility", 8u);
        target(state.buffers->coverage, "Hair.Coverage", 4u);
        target(state.buffers->layer1, "Hair.Layer1", 8u);
        target(state.buffers->layer2, "Hair.Layer2", 8u);
        target(state.buffers->compositeInfo, "Hair.CompositeInfo", 2u);
        target(state.buffers->reactiveMask, "Hair.ReactiveMask", 1u);
        target(state.buffers->coverageFar, "Hair.CoverageFar", 4u);
        target(state.buffers->occlusion, "Hair.Occlusion", 8u);
        target(state.buffers->splitGuess, "Hair.SplitGuess", 4u);
        if (state.buffers->occlusionCoarse) {
            const std::uint32_t tiles = ((stats.visibilityWidth + HAIR_RASTER_TILE_SIZE - 1u) / HAIR_RASTER_TILE_SIZE) *
                ((stats.visibilityHeight + HAIR_RASTER_TILE_SIZE - 1u) / HAIR_RASTER_TILE_SIZE);
            stats.targets.push_back(HairBufferUse{ "Hair.OcclusionCoarse", tiles * 4u, 1u, 1u, 1u });
            stats.targets.push_back(HairBufferUse{ "Hair.TileFlags", tiles * 4u, 1u, 1u, 1u });
            stats.targets.push_back(HairBufferUse{ "Hair.OcclusionHint", tiles * 4u, 1u, 1u, 1u });
        }
    }
    stats.selfCheck = state.selfCheck;
    stats.sim = state.DescribeSim();
    state.counterReadbackWanted = true;
    return stats;
}

HairSimStatus HairRuntime::State::DescribeSim()
{
    HairSimStatus status = simStatus;
    status.settings = sim;
    status.guidePoints = guideRows.used;
    for (const auto& instance : instances) {
        if (instance.simMetrics.valid) status.metrics.push_back(instance.simMetrics);
    }
    simReadbackWanted = true;
    return status;
}

void HairRuntime::SetSimSettings(const HairSimSettings& settings)
{
    HairSimSettings clamped = settings;
    clamped.damping = (std::max)(settings.damping, 0.0f);
    clamped.stretchCompliance = (std::max)(settings.stretchCompliance, 0.0f);
    clamped.bendCompliance = (std::max)(settings.bendCompliance, 0.0f);
    clamped.shapeCompliance = (std::max)(settings.shapeCompliance, 0.0f);
    clamped.stepSeconds = std::clamp(settings.stepSeconds, 1.0e-3f, 0.1f);
    clamped.substeps = std::clamp(settings.substeps, 1u, 64u);
    clamped.maxStepsPerFrame = std::clamp(settings.maxStepsPerFrame, 1u, 16u);
    clamped.gustAmplitude = (std::max)(settings.gustAmplitude, 0.0f);
    clamped.friction = std::clamp(settings.friction, 0.0f, 1.0f);
    clamped.collisionMargin = (std::max)(settings.collisionMargin, 0.0f);
    clamped.teleportDistance = (std::max)(settings.teleportDistance, 1.0e-3f);
    clamped.frameSeconds = std::clamp(settings.frameSeconds, 0.0f, 1.0f);
    clamped.lodFullCoverage = (std::max)(settings.lodFullCoverage, 1.0e-4f);
    clamped.lodLevel0Coverage = std::clamp(settings.lodLevel0Coverage, 1.0e-5f, clamped.lodFullCoverage * 0.999f);
    clamped.lodOffCoverage = std::clamp(settings.lodOffCoverage, 1.0e-6f, clamped.lodLevel0Coverage * 0.999f);
    clamped.lodRate = (std::max)(settings.lodRate, 0.0f);
    clamped.lodForceLevel = settings.lodForceLevel < 0.0f ? -1.0f : (std::min)(settings.lodForceLevel, static_cast<float>(HAIR_MAX_GUIDE_LEVELS));
    clamped.promoteSeconds = std::clamp(settings.promoteSeconds, 0.0f, 10.0f);
    clamped.demoteSeconds = std::clamp(settings.demoteSeconds, 0.0f, 10.0f);
    clamped.lodViewGraceSeconds = std::clamp(settings.lodViewGraceSeconds, 0.0f, 60.0f);
    clamped.lodSettleSeconds = std::clamp(settings.lodSettleSeconds, 0.0f, 60.0f);
    clamped.guideKeepSeconds = (std::max)(settings.guideKeepSeconds, 0.0f);
    clamped.inertiaScale = std::clamp(settings.inertiaScale, 0.0f, 1.0f);
    clamped.maxSpeed = (std::max)(settings.maxSpeed, 0.0f);
    clamped.rodBendCompliance = (std::max)(settings.rodBendCompliance, 0.0f);
    clamped.rodShapeCompliance = (std::max)(settings.rodShapeCompliance, 0.0f);
    clamped.cosseratIterations = std::clamp(settings.cosseratIterations, 1u, 64u);
    clamped.cosseratStretchRatio = std::clamp(settings.cosseratStretchRatio, 1.0e-4f, 1.0e4f);
    clamped.cosseratStretchPasses = (std::min)(settings.cosseratStretchPasses, 3u);
    clamped.cosseratShapeCompliance = (std::max)(settings.cosseratShapeCompliance, 0.0f);
    clamped.tierFarCoverage = (std::max)(settings.tierFarCoverage, 0.0f);
    clamped.tierNearCoverage = (std::max)(settings.tierNearCoverage, clamped.tierFarCoverage);
    clamped.tierFarDistance = (std::max)(settings.tierFarDistance, 0.0f);
    clamped.tierHysteresis = std::clamp(settings.tierHysteresis, 0.0f, 0.9f);
    clamped.tierMinSeconds = (std::max)(settings.tierMinSeconds, 0.0f);
    clamped.tierMidGridResolution = std::clamp(settings.tierMidGridResolution, 4u, 256u);
    clamped.pgiTierSeconds = (std::max)(settings.pgiTierSeconds, 0.0f);
    clamped.sleepSpeed = (std::max)(settings.sleepSpeed, 0.0f);
    clamped.airResolution = std::clamp(settings.airResolution, 4u, 64u); // stage 4 M2
    clamped.airHeroResolution = std::clamp(settings.airHeroResolution, 4u, 64u);
    clamped.airHeroCoverage = (std::max)(settings.airHeroCoverage, 0.0f);
    clamped.airMargin = std::clamp(settings.airMargin, 0.0f, 4.0f);
    clamped.airInterval = std::clamp(settings.airInterval, 1u, 8u);
    clamped.airVorticity = std::clamp(settings.airVorticity, 0.0f, 10.0f);
    clamped.airPressureIterations = std::clamp(settings.airPressureIterations, 0u, 200u);
    clamped.airOverRelaxation = std::clamp(settings.airOverRelaxation, 0.5f, 1.95f);
    clamped.airSleepSpeed = (std::max)(settings.airSleepSpeed, 0.0f);
    clamped.airFadeSeconds = (std::max)(settings.airFadeSeconds, 0.0f);
    clamped.sleepSeconds = std::clamp(settings.sleepSeconds, 0.0f, 4.0f);
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (clamped.enabled && !state.sim.enabled) {
        // A fresh start: the guides go to their rest pose in the first simulated frame of each instance.
        state.simAccumulator = 0.0;
        state.simStatus = HairSimStatus{};
        for (auto& instance : state.instances) instance.simMetrics = HairSimMetrics{};
    }
    if (clamped.solver != state.sim.solver) {
        // Each solver keeps its own state in the guide rows (the rod solver its frames): a change starts every guide again.
        for (auto& instance : state.instances) instance.simResetRequested = true;
    }
    state.sim = clamped;
}

void HairRuntime::SetSimTrace(std::uint32_t mode, std::uint32_t instance, std::uint32_t rank, float speed)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    state.traceMode = mode;
    state.traceSpeed = (std::max)(speed, 0.0f);
    state.traceHeader.fill(0u);
    state.traceHeader[0] = mode == HAIR_SIM_TRACE_MODE_GUIDE ? HAIR_SIM_TRACE_STATE_TRACING
        : mode == HAIR_SIM_TRACE_MODE_AUTO || mode == HAIR_SIM_TRACE_MODE_STRAIN ? HAIR_SIM_TRACE_STATE_ARMED
                                                             : HAIR_SIM_TRACE_STATE_FULL;
    state.traceHeader[1] = mode == HAIR_SIM_TRACE_MODE_GUIDE ? instance : HAIR_INVALID_INDEX;
    state.traceHeader[2] = mode == HAIR_SIM_TRACE_MODE_GUIDE ? rank : HAIR_INVALID_INDEX;
    state.traceHeaderPending = true;
}

HairSimSettings HairRuntime::SimSettings() const
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->sim;
}

void HairRuntime::ResetSimulation()
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    state.simAccumulator = 0.0;
    state.simStatus = HairSimStatus{};
    for (auto& instance : state.instances) {
        instance.simResetRequested = true;
        instance.simStateValid = false; // an instance that is not simulated gives its rows back in the next frame
        instance.simEvicted = false;
    }
}

bool HairRuntime::SetInstanceSimLevel(std::uint32_t instance, float level, std::string& error)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (instance >= state.instances.size()) {
        error = "no hair instance " + std::to_string(instance);
        return false;
    }
    state.instances[instance].simForceLevel = level < 0.0f ? -1.0f : level;
    return true;
}

std::optional<std::uint32_t> HairRuntime::SetTieReleased(std::uint32_t instance, std::uint32_t tie, bool released, std::string& error)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (instance >= state.instances.size()) {
        error = "no hair instance " + std::to_string(instance);
        return std::nullopt;
    }
    Instance& target = state.instances[instance];
    const std::size_t ties = target.info.asset < state.assets.size() ? state.assets[target.info.asset].groom.ties.size() : 0u;
    if (tie >= ties) {
        error = "hair instance " + std::to_string(instance) + " has " + std::to_string(ties) + " ties";
        return std::nullopt;
    }
    target.tieReleased = released ? target.tieReleased | (1u << tie) : target.tieReleased & ~(1u << tie);
    spdlog::info("Hair: instance {} tie {} {} (released mask {:#x})", instance, tie, released ? "released" : "tied", target.tieReleased);
    return target.tieReleased;
}

bool HairRuntime::SetCover(std::uint32_t instance, const HairCoverRequest& request, bool release, std::string& error)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (instance >= state.instances.size()) {
        error = "no hair instance " + std::to_string(instance);
        return false;
    }
    Instance& target = state.instances[instance];
    auto& cover = target.cover;
    if (release) {
        if (cover.phase == 0u || cover.phase == HAIR_COVER_RELEASE) {
            error = "hair instance " + std::to_string(instance) + " has no cover to release";
            return false;
        }
        cover.phase = HAIR_COVER_RELEASE;
        cover.seconds = 0.0;
        cover.start = false;
        spdlog::info("Hair: instance {} cover on '{}' released", instance, cover.request.entity);
        return true;
    }
    if (request.entity.empty() || !(request.radii.x > 0.0f && request.radii.y > 0.0f && request.radii.z > 0.0f)) {
        error = "hair.cover needs an entity and radii above 0";
        return false;
    }
    const std::uint32_t guides = target.info.asset < state.assets.size() ? state.assets[target.info.asset].groom.GuideCount() : 0u;
    if (cover.pinBase == HAIR_INVALID_INDEX || cover.pinRows != guides) {
        if (cover.pinBase != HAIR_INVALID_INDEX) state.coverRows.Free(cover.pinBase, cover.pinRows);
        cover.pinBase = HAIR_INVALID_INDEX;
        cover.pinRows = 0u;
        const auto base = state.coverRows.Allocate(guides);
        if (!base) {
            error = "the covers' pin rows are full (" + std::to_string(state.capacities.coverGuides) + " guides)";
            cover.phase = 0u;
            return false;
        }
        cover.pinBase = *base;
        cover.pinRows = guides;
    }
    cover.request = request;
    const float axisLength = std::sqrt(request.axis.x * request.axis.x + request.axis.y * request.axis.y + request.axis.z * request.axis.z);
    cover.request.axis = axisLength > 0.0f ? request.axis * (1.0f / axisLength) : Float3{ 0.0f, 1.0f, 0.0f };
    cover.request.margin = (std::max)(request.margin, 0.0f);
    cover.request.blendSeconds = (std::max)(request.blendSeconds, 0.0f);
    cover.request.releaseSeconds = (std::max)(request.releaseSeconds, 0.0f);
    cover.phase = HAIR_COVER_EQUIP;
    cover.seconds = 0.0;
    cover.start = true;
    cover.found = false;
    cover.share = 0.0f;
    spdlog::info("Hair: instance {} covered by '{}' (blend {} s)", instance, request.entity, cover.request.blendSeconds);
    return true;
}

std::optional<HairCoverStatus> HairRuntime::CoverStatus(std::uint32_t instance)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (instance >= state.instances.size()) return std::nullopt;
    const auto& cover = state.instances[instance].cover;
    HairCoverStatus status;
    status.phase = cover.phase == HAIR_COVER_EQUIP ? "equip" : cover.phase == HAIR_COVER_HELD ? "held" : cover.phase == HAIR_COVER_RELEASE ? "release" : "none";
    status.entity = cover.request.entity;
    status.seconds = static_cast<float>(cover.seconds);
    status.share = cover.share;
    status.slot = cover.slot;
    status.pinRows = cover.pinRows;
    return status;
}

bool HairRuntime::SetColliders(std::uint32_t instance, const std::vector<HairCollider>& colliders, const std::string& bodyEntity, std::string& error)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (instance >= state.instances.size()) {
        error = "no hair instance " + std::to_string(instance);
        return false;
    }
    Instance& target = state.instances[instance];
    const std::size_t most = HAIR_MAX_COLLIDERS_PER_INSTANCE - target.meshFields.size();
    if (colliders.size() > most) {
        error = "an instance takes at most " + std::to_string(most) + " colliders (" + std::to_string(HAIR_MAX_COLLIDERS_PER_INSTANCE) +
            " less its mesh colliders)";
        return false;
    }
    target.colliders = colliders;
    target.colliderSceneIDs.assign(colliders.size(), 0u);
    target.colliderBoxes.clear();
    target.collidersChanged = true;
    if (target.bodyEntity != bodyEntity) {
        target.bodyEntity = bodyEntity;
        target.bodySceneID = 0u;
    }
    return true;
}

bool HairRuntime::SetMeshCollider(std::uint32_t instance, const HairMeshColliderRequest& request, std::string& error)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (instance >= state.instances.size()) {
        error = "no hair instance " + std::to_string(instance);
        return false;
    }
    Instance& target = state.instances[instance];
    target.collidersChanged = true;
    target.gpuValid = false;
    if (!request.add) target.meshFields.clear(); // (a field no one names any more is freed by the next frame's PlanColliders)
    if (request.entity.empty()) return true;
    const HairMeshColliderRequest wanted = ClampFieldRequest(request);
    for (const auto& field : target.meshFields) {
        if (field->request == wanted) return true; // it has it already
    }
    if (target.colliders.size() + target.meshFields.size() >= HAIR_MAX_COLLIDERS_PER_INSTANCE) {
        error = "the instance has " + std::to_string(target.colliders.size() + target.meshFields.size()) + " colliders (at most " +
            std::to_string(HAIR_MAX_COLLIDERS_PER_INSTANCE) + ")";
        return false;
    }
    auto field = FindOrMakeField(state.fields, state.capacities.meshFields, wanted);
    if (!field) {
        error = "every mesh field row is taken (" + std::to_string(state.capacities.meshFields) + ")";
        return false;
    }
    target.meshFields.push_back(std::move(field));
    return true;
}

std::optional<HairMeshColliderStatus> HairRuntime::MeshColliderStatus(std::uint32_t instance, const std::string& entity)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (instance >= state.instances.size()) return std::nullopt;
    const MeshField* found = nullptr;
    for (const auto& field : state.instances[instance].meshFields) {
        if (entity.empty() || field->request.entity == entity) {
            found = field.get();
            break;
        }
    }
    if (!found) return std::nullopt;
    const MeshField& collider = *found;
    HairMeshColliderStatus status;
    status.instance = instance;
    status.entity = collider.request.entity;
    status.error = collider.error;
    status.state = !collider.error.empty() ? "failed" : (collider.builds != 0u ? "ready" : "pending");
    if (collider.mesh) {
        status.proxyTriangles = collider.mesh->TriangleCount();
        status.proxyVertices = static_cast<std::uint32_t>(collider.mesh->positions.size());
        status.boundaryEdges = collider.mesh->boundaryEdges;
    }
    status.sourceTriangles = collider.sourceTriangles;
    status.skinned = collider.skeleton != nullptr;
    status.voxelMetres = collider.voxelMetres;
    status.resolution = { collider.box.resolution[0], collider.box.resolution[1], collider.box.resolution[2] };
    status.builds = collider.builds;
    status.cells = collider.slotCells;
    status.users = collider.users;
    status.row = collider.row;
    return status;
}

bool HairRuntime::SetSceneColliders(const std::vector<HairSceneColliderRequest>& colliders, std::string& error)
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (colliders.size() > state.capacities.sceneColliders) {
        error = "at most " + std::to_string(state.capacities.sceneColliders) + " scene colliders";
        return false;
    }
    state.sceneColliders.clear();
    for (const auto& request : colliders) {
        SceneCollider collider;
        collider.request = request;
        if (request.field) {
            collider.request.fieldRequest = ClampFieldRequest(request.fieldRequest);
            collider.request.fieldRequest.entity = request.entity;
            collider.field = FindOrMakeField(state.fields, state.capacities.meshFields, collider.request.fieldRequest);
            if (!collider.field) {
                error = "every mesh field row is taken (" + std::to_string(state.capacities.meshFields) + ")";
                state.sceneColliders.clear();
                return false;
            }
        }
        state.sceneColliders.push_back(std::move(collider));
    }
    return true;
}

HairRuntime::ColliderStatus HairRuntime::CollidersStatus()
{
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    ColliderStatus status;
    status.sceneColliders = static_cast<std::uint32_t>(state.sceneColliders.size());
    status.rows = state.colliderRows;
    for (const auto& entity : state.colliderEntities) status.entities += entity.sceneID != 0u ? 1u : 0u;
    for (const auto& field : state.fields) status.fields += field ? 1u : 0u;
    status.dropped = state.collidersDropped;
    for (const auto& instance : state.instances) {
        status.listLengths.push_back(static_cast<std::uint32_t>(instance.colliderList.size()));
        status.listFields.push_back(instance.listFields);
    }
    return status;
}

HairSimStatus HairRuntime::SimStatus()
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->DescribeSim();
}

// The fixed steps this frame takes: the frame's time goes into an accumulator and whole steps come out of it. A frame
// that would need more than maxStepsPerFrame takes that many and the rest of its time is dropped, so a long frame
// costs a bounded amount and the simulation runs slow instead.
std::uint32_t HairRuntime::State::PlanSimSteps(float deltaSeconds)
{
    const double step = sim.stepSeconds;
    simAccumulator += (std::max)(deltaSeconds, 0.0f);
    // The tolerance keeps a frame time that is one step, give or take rounding, at exactly one step a frame.
    auto steps = static_cast<std::uint64_t>((simAccumulator + step * 1.0e-3) / step);
    if (steps > sim.maxStepsPerFrame) {
        simStatus.droppedSeconds += simAccumulator - sim.maxStepsPerFrame * step;
        ++simStatus.cappedFrames;
        steps = sim.maxStepsPerFrame;
        simAccumulator = 0.0;
    } else {
        simAccumulator = (std::max)(simAccumulator - static_cast<double>(steps) * step, 0.0);
    }
    return static_cast<std::uint32_t>(steps);
}

// How the frame's per-object version follows the one the frame before bound, from each attached entity's row: its
// model matrix against the one bound then, and against its own previous model (the model of the scene update before,
// RendererSceneSync). A moving entity (previous != model) whose model is the one bound before is a repeat; one whose
// previous model is not the one bound before is a skip. Returns the time the frame simulates: `frameSeconds`, or with
// HairSimSettings::followPublication none on a repeat and twice it on a skip.
// Step S10e: whatever followPublication says, the simulation's previous pose (Hair.SimPrevious) is the model the frame
// before bound, for every attach mode: the frame then starts its colliders, mesh field, pins and goal where the hair was
// left. Before, only rigid instances under followPublication had it; the others started from the publication's previous
// model, a frame's turn away from the hair on every repeat or skip (rootShift corrects translation only), which put
// guide points 17-27 mm inside a turning mesh field at the start of a part.
float HairRuntime::State::TrackPublication(const HairFrameInputs& inputs, float frameSeconds)
{
    bool repeat = false;
    bool skip = false;
    // Step S4d's smoothed path: which instances' entity (and body) moved this frame, from which model, to update the pose
    // before once the frame's simulated time is known.
    std::size_t slot = 0u;
    for (auto& instance : instances) {
        const std::size_t index = slot++;
        const bool known = instance.publishedModelValid;
        instance.publishedModelValid = false;
        instance.simPreviousModel = known ? instance.publishedModel : XMFLOAT4X4{};
        if (instance.info.state != HairInstanceState::Attached) continue;
        const auto entity = br::extensions::FindSceneEntityRenderState(instance.stableSceneID);
        ObjectMatrices matrices{};
        if (!entity || !inputs.objects.image || inputs.objects.rowStride < sizeof(ObjectMatrices) ||
            entity->perObjectBufferIndex >= inputs.objects.rowCount ||
            !ReadImage(*inputs.objects.image, static_cast<std::size_t>(entity->perObjectBufferIndex) * inputs.objects.rowStride,
                &matrices, sizeof(matrices))) {
            continue;
        }
        const auto same = [](const XMFLOAT4X4& a, const XMFLOAT4X4& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; };
        if (known) {
            const bool moving = !same(matrices.previousModel, matrices.model);
            if (moving && same(matrices.model, instance.publishedModel)) repeat = true;
            else if (moving && !same(matrices.previousModel, instance.publishedModel)) skip = true;
        }
        instance.publishedModel = matrices.model;
        instance.publishedModelValid = true;
    }
    if (repeat) ++simStatus.publicationRepeats;
    else if (skip) ++simStatus.publicationSkips;
    return !sim.followPublication ? frameSeconds : repeat ? 0.0f : skip ? 2.0f * frameSeconds : frameSeconds;
}

// Simulation LOD: each drawn instance's simulation level for this frame, and whether it is simulated at all. An instance
// is simulated while a view shows part of it (OnScreenExtent), at the level its size on screen asks for: its coverage,
// or the part of that inside the view when less is, though never less than level 0 alone. Those levels are scaled down
// together when they pass the point budget, and an instance's level moves toward its own at a limited rate.
//
// An instance whose coverage has brought its level down to 0 stays simulated for as long as its guides take to blend
// back onto the rigid pose, then stops. One that no view shows stops as it is, once it has been out of view for
// lodViewGraceSeconds, and its guide rows keep its shape: when a view shows it again it goes on from that
// (HAIR_SIM_FLAG_KEEP_SHAPE), in the frame it enters. An instance with no such shape that would be simulated in view is
// started out of view too, at level 0 alone, and stops like any other once it has had lodSettleSeconds: it settles
// before a view can turn to it.
//
// A simulated instance holds guide rows, and this is where they are lent and taken back (HairGuideRowStats has the
// rules). An instance in view that cannot get any is not simulated (simStarved): it follows its roots rigidly.
void HairRuntime::State::PlanSimLevels(const HairFrameInputs& inputs, float simulatedSeconds)
{
    guideClock += simulatedSeconds;
    std::vector<Instance*> drawn;
    for (auto& instance : instances) {
        instance.simUnseen = false;
        instance.simPlanned = false;
        instance.simUnsettled = false;
        instance.simStarted = false;
        if (instance.info.state != HairInstanceState::Attached) continue;
        const auto entity = br::extensions::FindSceneEntityRenderState(instance.stableSceneID);
        if (!entity || entity->perObjectBufferIndex >= inputs.objects.rowCount) continue;
        const Asset& asset = assets[instance.info.asset];
        const BuiltGroom& groom = asset.groom;
        const auto levels = static_cast<float>(groom.GuideLevelCount());
        // Without the entity's matrices on the CPU neither its coverage nor where it is on screen is known: every guide
        // is simulated. So is a groom whose roots follow their own joints: its bounds on the CPU do not follow them.
        instance.simCoverage = 0.0f;
        instance.simDistance = 0.0f;
        instance.simViewExtent = kWholeView;
        instance.simInView = true;
        instance.simTarget = levels;
        ObjectMatrices matrices{};
        if (instance.info.mode != HairAttachMode::PerRoot && inputs.objects.image && inputs.objects.rowStride >= sizeof(ObjectMatrices) &&
            ReadImage(*inputs.objects.image, static_cast<std::size_t>(entity->perObjectBufferIndex) * inputs.objects.rowStride,
                &matrices, sizeof(matrices))) {
            const XMMATRIX model = XMLoadFloat4x4(&matrices.model);
            XMMATRIX toWorld = model;
            if (instance.info.mode == HairAttachMode::Bone && instance.skeleton && entity->skinningInstanceSlot != HAIR_INVALID_INDEX) {
                const auto pose = instance.skeleton->GetBoneMatrices();
                const auto inverseBind = instance.skeleton->GetInverseBindMatrices();
                if (instance.attachBone < (std::min)(pose.size(), inverseBind.size())) {
                    toWorld = XMMatrixMultiply(XMMatrixMultiply(inverseBind[instance.attachBone], pose[instance.attachBone]), model);
                }
            }
            const Float3 center = Store(XMVector3Transform(XMVectorSetW(Load((groom.boundsMin + groom.boundsMax) * 0.5f), 1.0f), toWorld));
            const float scale = XMVectorGetX(XMVector3Length(model.r[0]));
            const float radius = 0.5f * Length(groom.boundsMax - groom.boundsMin) * scale;
            instance.simDistance = Distance(center, inputs.cameraPosition);
            instance.simCoverage = radius * inputs.mainView.projectionScaleY / (std::max)(instance.simDistance, 1.0e-3f);
            instance.simViewExtent =
                OnScreenExtent(inputs, center, (asset.cullRadius * (1.0f + kSimViewRadiusMargin) + HAIR_CULL_WIDTH_MARGIN) * scale);
            instance.simInView = instance.simViewExtent > 0.0f;
            const float byCoverage = SimLevelForCoverage(sim, instance.simCoverage, levels);
            if (!instance.simInView) {
                instance.simTarget = (std::min)(byCoverage, 1.0f); // what it settles at, unseen
            } else if (byCoverage >= 1.0f) {
                instance.simTarget =
                    (std::max)(SimLevelForCoverage(sim, (std::min)(instance.simCoverage, instance.simViewExtent), levels), 1.0f);
            } else {
                instance.simTarget = byCoverage;
            }
        }
        const float force = instance.simForceLevel >= 0.0f ? instance.simForceLevel : sim.lodForceLevel;
        if (force >= 0.0f) {
            // A forced level is for testing: it holds wherever the instance is.
            instance.simTarget = (std::min)(force, levels);
            instance.simInView = true;
        }
        instance.simPlanned = true;
        drawn.push_back(&instance);
    }
    for (auto& instance : instances) instance.simStarved = instance.simStarved && instance.simPlanned;

    if (sim.lodPointBudget != 0u) {
        const auto points = [&](float scale) {
            std::uint64_t sum = 0u;
            for (const Instance* instance : drawn) sum += assets[instance->info.asset].SimulatedPoints(instance->simTarget * scale);
            return sum;
        };
        if (points(1.0f) > sim.lodPointBudget) {
            float fits = 0.0f;
            float over = 1.0f;
            for (int step = 0; step < 24; ++step) {
                const float middle = 0.5f * (fits + over);
                (points(middle) > sim.lodPointBudget ? over : fits) = middle;
            }
            // Never below level 0 alone: the budget does not turn an instance off.
            for (Instance* instance : drawn) instance->simTarget = (std::max)(instance->simTarget * fits, (std::min)(instance->simTarget, 1.0f));
        }
    }

    // A budget that fell below what is lent out: kept shapes go, then instances simulated out of view, then the
    // smallest instances in view, which then follow rigidly.
    while (guideRows.used > GuideRowBudget()) {
        Instance* victim = PickGuideRowVictim(true);
        if (!victim) break;
        EvictGuideRows(*victim, false);
    }

    // Rows go first to the instances a view shows, the largest on screen first.
    std::ranges::stable_sort(drawn, [](const Instance* a, const Instance* b) {
        return a->simInView != b->simInView ? a->simInView : a->simCoverage > b->simCoverage;
    });
    for (Instance* instance : drawn) {
        const bool forced = instance->simForceLevel >= 0.0f || sim.lodForceLevel >= 0.0f;
        instance->simOutOfViewSeconds = instance->simInView ? 0.0 : instance->simOutOfViewSeconds + simulatedSeconds;
        const bool wasStarved = std::exchange(instance->simStarved, false);
        if (!instance->simActive) {
            if (instance->simTarget <= 0.0f || (!forced && instance->simTarget < kSimLevelStart)) {
                // Too small on screen to be simulated, in view or out of it: a kept shape has no use.
                ReleaseGuideRows(*instance);
                instance->simEvicted = false;
                continue;
            }
            if (!instance->simInView) {
                // Out of view it starts only to settle, when its rows hold no shape to go on from; and not again once
                // that was taken from it. It takes free rows only.
                if (instance->simStateValid || !(sim.lodSettleSeconds > 0.0f) || instance->simEvicted) {
                    instance->simUnseen = true;
                    continue;
                }
                if (!AcquireGuideRows(*instance, false)) {
                    instance->simUnseen = instance->simUnsettled = true;
                    continue;
                }
            } else if (!AcquireGuideRows(*instance, true)) {
                // No rows to be had: it follows its roots rigidly, and asks again every frame.
                instance->simStarved = true;
                guideStats.allocationFailures += wasStarved ? 0u : 1u;
                continue;
            }
            instance->simEvicted = false;
            instance->simActive = true;
            instance->simStarted = true;
            instance->simMoving = false;
            instance->simOffSeconds = 0.0;
            if (instance->simStateValid) {
                // It goes on from the shape it was left in, with the guides that were simulated then: at the level it
                // had, from which the level moves like any other.
                instance->simLevel = (std::min)(instance->simTarget, instance->simLevel);
            } else {
                // It starts with every guide on its rigid pose, which is where its strands are: at its level at once.
                instance->simLevel = instance->simTarget;
                instance->simSettledSeconds = 0.0;
            }
        } else if (!instance->simInView && instance->simOutOfViewSeconds >= sim.lodViewGraceSeconds &&
            instance->simSettledSeconds >= sim.lodSettleSeconds) {
            // No view needs it: it stops as it is. A level of 0 was on its way to the rigid pose, and starts from there.
            instance->simActive = false;
            instance->simStateValid = instance->simLevel > 0.0f;
            instance->simUnseen = instance->simTarget >= kSimLevelStart;
            if (!instance->simStateValid) ReleaseGuideRows(*instance);
            continue;
        } else if (forced) {
            instance->simLevel = instance->simTarget;
        } else {
            const float difference = instance->simTarget - instance->simLevel;
            instance->simMoving = difference != 0.0f &&
                (instance->simMoving || instance->simTarget <= 0.0f || std::abs(difference) > kSimLevelDeadband);
            if (instance->simMoving) {
                const float most = sim.lodRate * simulatedSeconds;
                instance->simLevel = (std::max)(instance->simLevel + std::clamp(difference, -most, most), 0.0f);
            }
        }
        instance->simSettledSeconds += simulatedSeconds;
        if (instance->simLevel > 0.0f) {
            instance->simOffSeconds = 0.0;
            continue;
        }
        instance->simOffSeconds += simulatedSeconds;
        if (instance->simOffSeconds >= sim.demoteSeconds + 2.0 * sim.stepSeconds) {
            // Its guides are on the rigid pose: there is no shape to keep.
            instance->simActive = false;
            ReleaseGuideRows(*instance);
        }
    }

    // Step S9: each simulated instance's crowd tier. One that starts takes its tier at once; one that is simulated changes
    // tier once its coverage is past a boundary by the hysteresis and it has been in its tier tierMinSeconds. Guided
    // interpolation (the near tier's, with a mesh collider) fades in and out over pgiTierSeconds.
    for (Instance* instance : drawn) {
        if (!instance->simActive) continue;
        const bool rig = assets[instance->info.asset].rig;
        const std::uint32_t wanted = TierFor(sim, instance->tier, instance->simCoverage, instance->simDistance, rig, instance->simStarted);
        instance->tierSeconds += simulatedSeconds;
        if (instance->simStarted) {
            instance->tier = wanted;
            instance->tierSeconds = 0.0;
            instance->pgiTierWeight = wanted == HAIR_SIM_TIER_NEAR && instance->listFields != 0u ? 1.0f : 0.0f;
        } else if (wanted != instance->tier && instance->tierSeconds >= sim.tierMinSeconds) {
            instance->tier = wanted;
            instance->tierSeconds = 0.0;
            ++simStatus.tierChanges;
        }
        // Stage 4 M0's item 0 (orchestrator decision): guided interpolation is the near tier's only for an instance with a mesh
        // collider (hair.mesh_collider); with capsules it buys nothing (docs/hair.md, "Render strands by guided interpolation (S8b)").
        const float goal = instance->tier == HAIR_SIM_TIER_NEAR && instance->listFields != 0u ? 1.0f : 0.0f; // (step S11d: any field in its list)
        const float most = sim.pgiTierSeconds > 0.0f ? simulatedSeconds / sim.pgiTierSeconds : 1.0f;
        instance->pgiTierWeight += std::clamp(goal - instance->pgiTierWeight, -most, most);
        // Stage 4 M2: the local air field is the near tier's, with the physical drag and airflow on. Its guides fade into it and
        // out of it over airFadeSeconds (one that starts takes it at once).
        const float airGoal = AirFieldWanted(sim, instance->tier) ? 1.0f : 0.0f;
        if (instance->simStarted) {
            instance->airFieldWeight = airGoal;
        } else {
            const float airMost = sim.airFadeSeconds > 0.0f ? simulatedSeconds / sim.airFadeSeconds : 1.0f;
            instance->airFieldWeight += std::clamp(airGoal - instance->airFieldWeight, -airMost, airMost);
        }
    }

    // Kept shapes: one that was reset away goes back at once, and one older than guideKeepSeconds when that is set.
    for (auto& instance : instances) {
        if (instance.guideRowBase == HAIR_INVALID_INDEX || (instance.simActive && instance.simPlanned)) continue;
        if (!instance.simActive && !instance.simStateValid) {
            ReleaseGuideRows(instance);
        } else if (sim.guideKeepSeconds > 0.0f && guideClock - instance.simLastSimulated >= sim.guideKeepSeconds) {
            EvictGuideRows(instance, true);
        }
    }
}

std::shared_ptr<const HairGpuBuffers> HairRuntime::GpuBuffers() const
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->buffers;
}

HairFramePlan HairRuntime::FramePlan() const
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->plan;
}

void HairRuntime::SetLodSettings(const HairLodSettings& settings)
{
    HairLodSettings clamped = settings;
    clamped.errorPixels = (std::max)(settings.errorPixels, 1.0e-3f);
    clamped.maxWidthScale = (std::max)(settings.maxWidthScale, 1.0f);
    clamped.minDetail = std::clamp(settings.minDetail, 1.0e-4f, 1.0f);
    clamped.forceDetail = std::clamp(settings.forceDetail, 0.0f, 1.0f);
    clamped.segmentPixels = (std::max)(settings.segmentPixels, 0.25f);
    clamped.detailExponent = std::clamp(settings.detailExponent, 1.0f, 3.0f);
    std::scoped_lock lock(m_state->mutex);
    m_state->lod = clamped;
}

HairLodSettings HairRuntime::LodSettings() const
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->lod;
}

void HairRuntime::SetRenderSettings(const HairRenderSettings& settings)
{
    HairRenderSettings clamped = settings;
    clamped.depthAlpha = std::clamp(settings.depthAlpha, 0.0f, 1.0f);
    clamped.coverageSaturation = (std::max)(settings.coverageSaturation, 0.0f);
    clamped.reactiveStrength = std::clamp(settings.reactiveStrength, 0.0f, 1.0f);
    clamped.reactivePixels = (std::max)(settings.reactivePixels, 1.0e-3f);
    clamped.ambient = (std::max)(settings.ambient, 0.0f);
    clamped.saturation = std::clamp(settings.saturation, 4.0f, 1000.0f);
    clamped.autoWidthPixels = (std::max)(settings.autoWidthPixels, 0.0f);
    clamped.hiddenDetail = std::clamp(settings.hiddenDetail, 0.02f, 1.0f);
    clamped.detailRateUp = std::clamp(settings.detailRateUp, 0.001f, 1.0f);
    clamped.detailRateDown = std::clamp(settings.detailRateDown, 0.001f, 1.0f);
    std::scoped_lock lock(m_state->mutex);
    m_state->render = clamped;
}

HairRenderSettings HairRuntime::RenderSettings() const
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->render;
}

void HairRuntime::SetVolumeSettings(const HairVolumeSettings& settings)
{
    HairVolumeSettings clamped = settings;
    clamped.voxelPixels = std::clamp(settings.voxelPixels, 0.5f, 256.0f);
    clamped.maxResolution = std::clamp(settings.maxResolution, 2u, 256u);
    clamped.steps = std::clamp(settings.steps, 1u, 64u);
    clamped.environmentSteps = std::clamp(settings.environmentSteps, 1u, 64u);
    clamped.bias = std::clamp(settings.bias, 0.0f, 8.0f);
    clamped.densityFactor = std::clamp(settings.densityFactor, 0.0f, 1.0f);
    clamped.margin = std::clamp(settings.margin, 0.0f, 2.0f);
    clamped.scalpDepth = (std::min)(settings.scalpDepth, 16u);
    std::scoped_lock lock(m_state->mutex);
    m_state->volume = clamped;
}

HairVolumeSettings HairRuntime::VolumeSettings() const
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->volume;
}

void HairRuntime::SetShadowSettings(const HairShadowSettings& settings)
{
    HairShadowSettings clamped = settings;
    clamped.detailScale = std::clamp(settings.detailScale, 0.25f, 64.0f);
    clamped.forceDetail = std::clamp(settings.forceDetail, 0.0f, 1.0f);
    clamped.receiverBias = std::clamp(settings.receiverBias, 0.0f, 1.0f);
    clamped.dynamicRadius = std::clamp(settings.dynamicRadius, 0.0f, 10000.0f);
    std::scoped_lock lock(m_state->mutex);
    m_state->shadows = clamped;
}

HairShadowSettings HairRuntime::ShadowSettings() const
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->shadows;
}

void HairRuntime::SetShadowInvalidationQueue(std::shared_ptr<VirtualShadowInvalidationQueue> queue)
{
    std::scoped_lock lock(m_state->mutex);
    m_state->shadowQueue = std::move(queue);
}

float HairRuntime::RequestedDynamicShadowRadius() const
{
    return m_state->shadowDynamicRadius.load(std::memory_order_relaxed);
}

void HairRuntime::NoteShadowPasses(std::uint64_t frameNumber)
{
    m_state->shadowPassFrame.store(frameNumber, std::memory_order_relaxed);
}

// Shadow casting for the frame: whether hair is drawn into the sun's shadow map, and which of the map's cached pages
// have to be drawn again because the hair over them changed. Hair is a deformable caster (hairShadow.hlsl): near the
// camera the shadow map redraws it every frame anyway, and the bounds enqueued here only reach the clipmaps beyond
// that (VirtualShadowInvalidationQueue::Drain masks them). A groom's bounds are enqueued, where it was and where it
// is, in a frame its matrix differs from the last frame's or it is simulated, when it starts or stops casting (attached,
// cleared, the feature switched), and when a control that changes what is drawn changes. A groom that stands still
// enqueues nothing.
void HairRuntime::State::PlanShadows(const HairFrameInputs& inputs, HairFramePlan& plan, std::uint64_t planClusters, std::uint64_t planPoints)
{
    const std::uint64_t total = shadowStats.totalInvalidations;
    const std::uint64_t dropped = shadowStats.droppedInvalidations;
    shadowStats = HairShadowStats{};
    shadowStats.totalInvalidations = total;
    shadowStats.droppedInvalidations = dropped;
    // A graph without a shadow map has no shadow passes: one of them notes every frame it is updated in.
    const std::uint64_t passFrame = shadowPassFrame.load(std::memory_order_relaxed);
    const bool mapPresent = passFrame != kNoFrame && passFrame + 2u >= inputs.frameNumber;
    const bool active = shadows.enabled && render.path == HairRenderPath::Layered && mapPresent && !plan.instances.empty();
    shadowDynamicRadius.store(shadows.enabled && render.path == HairRenderPath::Layered && !instances.empty() ? shadows.dynamicRadius : 0.0f,
        std::memory_order_relaxed);

    std::vector<ShadowCaster> casters;
    if (active) {
        casters.resize(instances.size());
        for (const auto& dispatch : plan.instances) {
            Instance& instance = instances[dispatch.instanceIndex];
            const Asset& asset = assets[instance.info.asset];
            const BuiltGroom& groom = asset.groom;
            ShadowCaster& caster = casters[dispatch.instanceIndex];
            ++shadowStats.instances;
            // Where the groom is: the matrices PlanSimLevels reads. Without them it is redrawn every frame.
            const auto entity = br::extensions::FindSceneEntityRenderState(instance.stableSceneID);
            ObjectMatrices matrices{};
            if (!entity || !inputs.objects.image || inputs.objects.rowStride < sizeof(ObjectMatrices) ||
                !ReadImage(*inputs.objects.image, static_cast<std::size_t>(entity->perObjectBufferIndex) * inputs.objects.rowStride,
                    &matrices, sizeof(matrices))) {
                continue;
            }
            const XMMATRIX model = XMLoadFloat4x4(&matrices.model);
            XMMATRIX toWorld = model;
            bool posed = instance.info.mode == HairAttachMode::PerRoot;
            if (instance.info.mode == HairAttachMode::Bone && instance.skeleton && entity->skinningInstanceSlot != HAIR_INVALID_INDEX) {
                const auto pose = instance.skeleton->GetBoneMatrices();
                const auto inverseBind = instance.skeleton->GetInverseBindMatrices();
                if (instance.attachBone < (std::min)(pose.size(), inverseBind.size())) {
                    toWorld = XMMatrixMultiply(XMMatrixMultiply(inverseBind[instance.attachBone], pose[instance.attachBone]), model);
                }
            }
            const float scale = XMVectorGetX(XMVector3Length(model.r[0]));
            caster.valid = true;
            // A groom whose roots follow their own joints moves with a pose the CPU does not follow: as if simulated.
            caster.simulated = dispatch.simulated != 0u || posed;
            caster.center = Store(XMVector3Transform(XMVectorSetW(Load((groom.boundsMin + groom.boundsMax) * 0.5f), 1.0f), toWorld));
            caster.radius = (asset.cullRadius * (1.0f + kSimViewRadiusMargin) + HAIR_CULL_WIDTH_MARGIN) * scale;
            XMStoreFloat4x4(&caster.toWorld, toWorld);
        }
    }

    const bool redrawAll = active && (shadows.detailScale != shadowsDrawn.detailScale || shadows.forceDetail != shadowsDrawn.forceDetail ||
        shadows.coverage != shadowsDrawn.coverage);
    if (active) shadowsDrawn = shadows;
    const auto enqueue = [&](const ShadowCaster& caster) {
        VirtualShadowInvalidationBounds bounds;
        bounds.center = { caster.center.x, caster.center.y, caster.center.z };
        bounds.radius = caster.radius;
        bounds.mobility = VirtualShadowCasterMobility::SkinnedOrDeformable;
        ++shadowStats.invalidations;
        ++shadowStats.totalInvalidations;
        if (!shadowQueue || !shadowQueue->Enqueue(bounds)) ++shadowStats.droppedInvalidations;
    };
    for (std::size_t index = 0u; index < (std::max)(casters.size(), shadowCasters.size()); ++index) {
        static const ShadowCaster none;
        const ShadowCaster& before = index < shadowCasters.size() ? shadowCasters[index] : none;
        const ShadowCaster& now = index < casters.size() ? casters[index] : none;
        if (!before.valid && !now.valid) continue;
        const bool changed = redrawAll || before.valid != now.valid || before.simulated || now.simulated ||
            std::memcmp(&before.toWorld, &now.toWorld, sizeof(XMFLOAT4X4)) != 0;
        if (!changed) continue;
        ++shadowStats.movedInstances;
        if (before.valid) enqueue(before);
        if (now.valid) enqueue(now);
    }
    shadowCasters = std::move(casters);

    shadowStats.active = active;
    plan.shadows = active;
    plan.shadowEvaluateGroups = active ? static_cast<std::uint32_t>((std::min<std::uint64_t>)(planClusters, capacities.shadowClusters)) : 0u;
    plan.shadowRasterRows = active ? static_cast<std::uint32_t>((std::min<std::uint64_t>)(planPoints, capacities.shadowPoolVertices)) : 0u;
}

// The frame's density volumes: which of the frame's instances get one, how fine, and where its voxels are. An instance
// gets one when a view shows any of its groom (OnScreenExtent, as for the simulation). Its box is the groom's rest
// bounds, grown by HairVolumeSettings::margin, in the space the groom's roots follow (the entity's, or the attach
// bone's); its voxels are cubes whose side is voxelPixels on screen at the groom's distance, but no smaller than
// gives maxResolution voxels along the box's longest side. The voxels are handed out in instance order from the start
// of the voxel buffer, anew every frame: nothing of a volume outlives its frame. Over the budget, every voxel is made
// larger by one factor; when even 2 voxels a side do not fit, the instances smallest on screen get none.
//
// It also keeps each instance's rows of the scatter table up to date with its material.
void HairRuntime::State::PlanVolumes(const HairFrameInputs& inputs, const HairUpload& upload, HairFramePlan& plan)
{
    const std::uint32_t highWater = volumeStats.highWaterVoxels;
    volumeStats = HairVolumeStats{};
    volumeStats.highWaterVoxels = highWater;
    volumeStats.capacityVoxels = capacities.volumeVoxels;
    volumeStats.budgetVoxels = volume.voxelBudget != 0u ? (std::min)(volume.voxelBudget, capacities.volumeVoxels) : capacities.volumeVoxels;
    for (auto& instance : instances) {
        instance.info.volumeResolution = {};
        instance.info.volumeVoxelSize = 0.0f;
    }
    std::vector<HairVolumeGPU> rows;
    if (volume.enabled && render.path == HairRenderPath::Layered && !plan.instances.empty()) {
        rows.resize(instances.size());
        struct Candidate {
            std::uint32_t index = 0u;
            XMMATRIX toRest{};
            Float3 boxMin{};
            Float3 extent{}; // of the box, in world units
            float scale = 1.0f;
            float voxel = 0.0f; // metres, before the budget's factor
            float viewExtent = 0.0f;
        };
        std::vector<Candidate> candidates;
        for (const auto& dispatch : plan.instances) {
            Instance& instance = instances[dispatch.instanceIndex];
            const Asset& asset = assets[instance.info.asset];
            const BuiltGroom& groom = asset.groom;

            // Its rows of the scatter table, for the material its row of the instance buffer holds.
            HairBsdfMaterial material;
            material.sigmaA = instance.gpu.sigmaA;
            material.betaM = instance.gpu.betaM;
            material.betaN = instance.gpu.betaN;
            material.alpha = instance.gpu.alpha;
            material.eta = instance.gpu.eta;
            if (!instance.scatterValid || std::memcmp(&material, &instance.scatterMaterial, sizeof(material)) != 0) {
                // Instances share materials: a table made before is not made again.
                auto cached = std::ranges::find_if(scatterCache,
                    [&](const auto& entry) { return std::memcmp(&entry.first, &material, sizeof(material)) == 0; });
                if (cached == scatterCache.end()) {
                    if (scatterCache.size() >= 64u) scatterCache.erase(scatterCache.begin());
                    scatterCache.emplace_back(material, HairScatterMakeTable(material));
                    cached = scatterCache.end() - 1;
                }
                const HairScatterTable& table = cached->second;
                upload(buffers->scatterTables, static_cast<std::size_t>(dispatch.instanceIndex) * HAIR_SCATTER_TABLE_ROWS * sizeof(HairScatterRow),
                    table.data(), table.size() * sizeof(HairScatterRow));
                instance.scatterMaterial = material;
                instance.scatterValid = true;
            }

            // Where the groom is: the matrices PlanSimLevels reads. A groom whose roots follow their own joints is
            // taken to follow its entity.
            const auto entity = br::extensions::FindSceneEntityRenderState(instance.stableSceneID);
            ObjectMatrices matrices{};
            if (!entity || !inputs.objects.image || inputs.objects.rowStride < sizeof(ObjectMatrices) ||
                !ReadImage(*inputs.objects.image, static_cast<std::size_t>(entity->perObjectBufferIndex) * inputs.objects.rowStride,
                    &matrices, sizeof(matrices))) {
                ++volumeStats.unknownInstances;
                continue;
            }
            const XMMATRIX model = XMLoadFloat4x4(&matrices.model);
            XMMATRIX toWorld = model;
            if (instance.info.mode == HairAttachMode::Bone && instance.skeleton && entity->skinningInstanceSlot != HAIR_INVALID_INDEX) {
                const auto pose = instance.skeleton->GetBoneMatrices();
                const auto inverseBind = instance.skeleton->GetInverseBindMatrices();
                if (instance.attachBone < (std::min)(pose.size(), inverseBind.size())) {
                    toWorld = XMMatrixMultiply(XMMatrixMultiply(inverseBind[instance.attachBone], pose[instance.attachBone]), model);
                }
            }
            Candidate candidate;
            candidate.index = dispatch.instanceIndex;
            candidate.scale = XMVectorGetX(XMVector3Length(model.r[0]));
            const Float3 center = Store(XMVector3Transform(XMVectorSetW(Load((groom.boundsMin + groom.boundsMax) * 0.5f), 1.0f), toWorld));
            candidate.viewExtent = OnScreenExtent(inputs, center,
                (asset.cullRadius * (1.0f + kSimViewRadiusMargin) + HAIR_CULL_WIDTH_MARGIN) * candidate.scale);
            if (!(candidate.viewExtent > 0.0f) || !(candidate.scale > 0.0f)) continue; // no view shows it
            const Float3 size = groom.boundsMax - groom.boundsMin;
            const float grow = volume.margin * (std::max)({ size.x, size.y, size.z });
            candidate.boxMin = groom.boundsMin - Float3{ grow, grow, grow };
            candidate.extent = (size + Float3{ 2.0f * grow, 2.0f * grow, 2.0f * grow }) * candidate.scale;
            const float longest = (std::max)({ candidate.extent.x, candidate.extent.y, candidate.extent.z });
            if (!(longest > 0.0f)) continue;
            const float pixelsPerMetre = inputs.mainView.projectionScaleY * 0.5f * static_cast<float>(inputs.renderHeight) /
                (std::max)(Distance(center, inputs.cameraPosition), 1.0e-3f);
            candidate.voxel = (std::max)(volume.voxelPixels / (std::max)(pixelsPerMetre, 1.0e-6f),
                1.0001f * longest / static_cast<float>(volume.maxResolution));
            XMVECTOR determinant;
            candidate.toRest = XMMatrixInverse(&determinant, toWorld);
            candidates.push_back(candidate);
        }

        // A voxel is never larger than half the box's longest side: the coarsest volume has 2 voxels along it.
        const auto voxelSize = [](const Candidate& candidate, float factor) {
            return (std::min)(candidate.voxel * factor, 0.5f * (std::max)({ candidate.extent.x, candidate.extent.y, candidate.extent.z }));
        };
        const auto resolution = [&](const Candidate& candidate, float factor) {
            const auto along = [&](float extent) {
                return std::clamp(static_cast<std::uint32_t>(std::ceil(extent / voxelSize(candidate, factor))), 1u, volume.maxResolution);
            };
            return UInt3{ along(candidate.extent.x), along(candidate.extent.y), along(candidate.extent.z) };
        };
        const auto voxelCount = [&](float factor) {
            std::uint64_t sum = 0u;
            for (const Candidate& candidate : candidates) {
                const UInt3 r = resolution(candidate, factor);
                sum += static_cast<std::uint64_t>(r.x) * r.y * r.z;
            }
            return sum;
        };
        float factor = 1.0f;
        const std::uint64_t budget = volumeStats.budgetVoxels;
        if (voxelCount(1.0f) > budget) {
            float fits = 2.0f;
            while (voxelCount(fits) > budget && fits < 65536.0f) fits *= 2.0f;
            if (voxelCount(fits) > budget) {
                // Even the coarsest do not fit: the smallest on screen go without.
                std::ranges::sort(candidates, [](const Candidate& a, const Candidate& b) { return a.viewExtent > b.viewExtent; });
                while (!candidates.empty() && voxelCount(fits) > budget) {
                    candidates.pop_back();
                    ++volumeStats.droppedVolumes;
                }
            } else {
                float over = 0.5f * fits;
                for (int step = 0; step < 16; ++step) {
                    const float middle = 0.5f * (fits + over);
                    (voxelCount(middle) > budget ? over : fits) = middle;
                }
            }
            factor = fits;
        }
        volumeStats.coarsening = factor;

        std::uint32_t base = 0u;
        for (const Candidate& candidate : candidates) {
            const float voxel = voxelSize(candidate, factor);
            HairVolumeGPU& row = rows[candidate.index];
            row.resolution = resolution(candidate, factor);
            row.voxelBase = base;
            row.voxelSize = voxel;
            base += row.resolution.x * row.resolution.y * row.resolution.z;
            // World to rest space, to the box's corner, to voxels.
            const float toVoxels = candidate.scale / voxel;
            XMFLOAT4X4 worldToGrid;
            XMStoreFloat4x4(&worldToGrid, XMMatrixMultiply(XMMatrixMultiply(candidate.toRest,
                XMMatrixTranslation(-candidate.boxMin.x, -candidate.boxMin.y, -candidate.boxMin.z)),
                XMMatrixScaling(toVoxels, toVoxels, toVoxels)));
            row.worldToGrid0 = { worldToGrid._11, worldToGrid._21, worldToGrid._31, worldToGrid._41 };
            row.worldToGrid1 = { worldToGrid._12, worldToGrid._22, worldToGrid._32, worldToGrid._42 };
            row.worldToGrid2 = { worldToGrid._13, worldToGrid._23, worldToGrid._33, worldToGrid._43 };
            Instance& instance = instances[candidate.index];
            instance.info.volumeResolution = { row.resolution.x, row.resolution.y, row.resolution.z };
            instance.info.volumeVoxelSize = voxel;
            ++volumeStats.volumes;
            volumeStats.largestResolution = (std::max)({ volumeStats.largestResolution, row.resolution.x, row.resolution.y, row.resolution.z });
            volumeStats.smallestVoxel = volumeStats.volumes == 1u ? voxel : (std::min)(volumeStats.smallestVoxel, voxel);
            volumeStats.largestVoxel = (std::max)(volumeStats.largestVoxel, voxel);
        }
        volumeStats.voxels = base;
        volumeStats.highWaterVoxels = (std::max)(volumeStats.highWaterVoxels, base);
        if (rows.size() != uploadedVolumes.size() ||
            std::memcmp(rows.data(), uploadedVolumes.data(), rows.size() * sizeof(HairVolumeGPU)) != 0) {
            upload(buffers->volumes, 0u, rows.data(), rows.size() * sizeof(HairVolumeGPU));
        }
        plan.volumeVoxels = base;
        plan.volumeRows = static_cast<std::uint32_t>(rows.size());
    }
    uploadedVolumes = std::move(rows);
    Use(kBufferVolumeVoxels, volumeStats.voxels);
}

namespace {

struct MaterialPreset {
    std::string_view name;
    float melanin; // Chiang's pigment concentration: eumelanin and pheomelanin together
    float redness; // the share of it that is pheomelanin
};
// Black and brown are the absorptions of pbrt-v4's figure 9.47 (eumelanin 8 and 2), blond its 0.143 rounded. The others
// are ours, chosen by eye.
constexpr MaterialPreset kMaterialPresets[] = {
    { "black", 8.0f, 0.0f }, { "brown", 2.0f, 0.0f }, { "blond", 0.15f, 0.0f },
    { "red", 0.6f, 0.9f },   { "grey", 0.03f, 0.0f }, { "white", 0.0f, 0.0f },
};

} // namespace

bool ApplyHairMaterialPreset(std::string_view name, HairMaterial& material)
{
    for (const auto& preset : kMaterialPresets) {
        if (preset.name != name) continue;
        material.sigmaA = HairSigmaAFromMelaninRedness(preset.melanin, preset.redness);
        return true;
    }
    return false;
}

const char* HairMaterialPresetNames() { return "black, brown, blond, red, grey or white"; }

bool HairRuntime::SetInstancePhysicalMaterial(std::uint32_t instance, const GroomPhysicalMaterial& material, std::string& error)
{
    std::scoped_lock lock(m_state->mutex);
    for (auto& candidate : m_state->instances) {
        if (candidate.info.id != instance) continue;
        candidate.info.physical = ClampPhysicalMaterial(material); // the next frame uploads the row that changed
        return true;
    }
    error = "no hair instance " + std::to_string(instance);
    return false;
}

bool HairRuntime::SetInstanceSolver(std::uint32_t instance, HairSolver solver, std::string& error)
{
    if (solver != HairSolver::Rod && solver != HairSolver::Fast) {
        error = "an instance's solver is rod or fast";
        return false;
    }
    std::scoped_lock lock(m_state->mutex);
    for (auto& candidate : m_state->instances) {
        if (candidate.info.id != instance) continue;
        candidate.info.solver = solver; // the next frame's plan dispatches its guides to that solver's kernel
        return true;
    }
    error = "no hair instance " + std::to_string(instance);
    return false;
}

bool HairRuntime::SetInstanceMaterial(std::uint32_t instance, const HairMaterial& material, std::string& error)
{
    std::scoped_lock lock(m_state->mutex);
    for (auto& candidate : m_state->instances) {
        if (candidate.info.id != instance) continue;
        candidate.info.material = material; // the next frame uploads the row that changed
        return true;
    }
    error = "no hair instance " + std::to_string(instance);
    return false;
}

void HairRuntime::SetDebugView(HairDebugView view)
{
    std::scoped_lock lock(m_state->mutex);
    m_state->debugView = view;
}

void HairRuntime::SetGuideDebug(const HairGuideDebugSettings& settings)
{
    std::scoped_lock lock(m_state->mutex);
    m_state->guideDebug = settings;
    m_state->guideDebug.metric = (std::min)(settings.metric, static_cast<std::uint32_t>(HAIR_GUIDE_METRIC_FILE));
    m_state->guideDebug.scale = (std::max)(settings.scale, 1.0e-9f);
}

HairGuideDebugSettings HairRuntime::GuideDebug() const
{
    std::scoped_lock lock(m_state->mutex);
    return m_state->guideDebug;
}

bool HairRuntime::SetGuideMetric(std::uint32_t asset, std::vector<float> values, std::string& error)
{
    std::scoped_lock lock(m_state->mutex);
    if (asset >= m_state->assets.size()) {
        error = "no hair asset " + std::to_string(asset);
        return false;
    }
    Asset& target = m_state->assets[asset];
    if (values.size() != target.groom.GuideCount()) {
        error = "the metric has " + std::to_string(values.size()) + " values; asset " + std::to_string(asset) + " has " +
            std::to_string(target.groom.GuideCount()) + " guides";
        return false;
    }
    target.guideMetric = std::move(values);
    target.guideMetricUploaded = false;
    return true;
}

bool HairRuntime::CaptureDebugView(const std::string& path, std::string& error)
{
    std::scoped_lock lock(m_state->mutex);
    if (m_state->debugCapture.state == HairDebugCapture::State::Pending) {
        error = "a capture to '" + m_state->debugCapture.path + "' is still pending";
        return false;
    }
    m_state->debugCapture = HairDebugCapture{};
    m_state->debugCapture.state = HairDebugCapture::State::Pending;
    m_state->debugCapture.path = path;
    m_state->debugCaptureRequested = true;
    return true;
}

bool HairRuntime::TakeDebugCaptureRequest(std::string& path)
{
    std::scoped_lock lock(m_state->mutex);
    if (!std::exchange(m_state->debugCaptureRequested, false)) return false;
    path = m_state->debugCapture.path;
    return true;
}

void HairRuntime::ReadDebugCapture(const std::string& path, org::Resource* presentationColor)
{
    const auto finish = [state = std::weak_ptr<State>(m_state), path](HairDebugCapture capture) {
        capture.path = path;
        capture.state = capture.error.empty() ? HairDebugCapture::State::Written : HairDebugCapture::State::Failed;
        if (capture.error.empty()) {
            spdlog::info("Hair: wrote the presented frame, {}x{}, to '{}'", capture.width, capture.height, path);
        } else {
            spdlog::error("Hair: debug view capture: {}", capture.error);
        }
        if (const auto locked = state.lock()) {
            std::scoped_lock lock(locked->mutex);
            locked->debugCapture = std::move(capture);
        }
    };
    auto* readbacks = br::GetReadbackCaptureService();
    if (!readbacks || !presentationColor) {
        HairDebugCapture capture;
        capture.error = readbacks ? "the frame has no presentation colour texture" : "the renderer has no readback service";
        finish(std::move(capture));
        return;
    }
    // After the graph: the texture as the frame's last pass left it.
    readbacks->RequestReadbackCaptureAfterGraph(presentationColor, {}, [finish, path](br::ReadbackCaptureResult&& result) {
        HairDebugCapture capture;
        capture.width = result.width;
        capture.height = result.height;
        const bool rgba = result.format == rhi::Format::R8G8B8A8_UNorm || result.format == rhi::Format::R8G8B8A8_UNorm_sRGB;
        const bool bgra = result.format == rhi::Format::B8G8R8A8_UNorm || result.format == rhi::Format::B8G8R8A8_UNorm_sRGB;
        if (result.layouts.empty() || result.width == 0u || result.height == 0u || (!rgba && !bgra)) {
            capture.error = "the presentation colour came back empty or in a format that is not 8-bit RGBA";
        } else {
            const auto& layout = result.layouts.front();
            const std::size_t needed = layout.offset + static_cast<std::size_t>(layout.rowPitch) * (result.height - 1u) +
                static_cast<std::size_t>(result.width) * 4u;
            if (result.data.size() < needed) {
                capture.error = "the readback is shorter than the image";
            } else if (!WriteBmp(path, result.data.data() + layout.offset, layout.rowPitch, result.width, result.height, rgba)) {
                capture.error = "cannot write '" + path + "'";
            }
        }
        finish(std::move(capture));
    });
}

bool HairRuntime::CaptureProbe(const std::string& path, std::string& error)
{
    std::scoped_lock lock(m_state->mutex);
    if (m_state->probe.state == HairDebugCapture::State::Pending) {
        error = "a probe to '" + m_state->probe.path + "' is still pending";
        return false;
    }
    m_state->probe = HairDebugCapture{};
    m_state->probe.state = HairDebugCapture::State::Pending;
    m_state->probe.path = path;
    m_state->probeRequested = true;
    return true;
}

org::Buffer* HairRuntime::State::DumpTarget(const std::string& name, std::size_t& stride) const
{
    if (name == "pool_vertices") {
        stride = sizeof(HairPoolVertex);
        return buffers ? buffers->poolVertices.get() : nullptr;
    }
    if (name == "visible_clusters") {
        stride = sizeof(HairVisibleCluster);
        return buffers ? buffers->visibleClusters.get() : nullptr;
    }
    if (name == "guide_points") {
        stride = sizeof(HairGuidePoint);
        return buffers ? buffers->guidePoints.get() : nullptr;
    }
    // The groom data and the instance rows, as uploaded: for working out from a frame's selection what it used.
    if (name == "instances") {
        stride = sizeof(HairInstanceGPU);
        return buffers ? buffers->instances.get() : nullptr;
    }
    if (name == "clusters") {
        stride = sizeof(HairClusterHeader);
        return buffers ? buffers->clusters.get() : nullptr;
    }
    if (name == "strands") {
        stride = sizeof(HairStrandRecord);
        return buffers ? buffers->strands.get() : nullptr;
    }
    if (name == "guide_bindings") {
        stride = sizeof(HairGuideBinding);
        return buffers ? buffers->guideBindings.get() : nullptr;
    }
    if (name == "sim_trace") {
        stride = 4u * sizeof(std::uint32_t);
        return buffers ? buffers->simTrace.get() : nullptr;
    }
    // Step S8a: the mesh colliders' rows, proxies, skinned proxies and fields.
    if (name == "collider_states") { // step S11d: HairColliderStateGPU rows, this frame's
        stride = sizeof(HairColliderStateGPU);
        return buffers ? buffers->colliders.get() : nullptr;
    }
    if (name == "scene_colliders") {
        stride = sizeof(HairSceneColliderGPU);
        return buffers ? buffers->sceneColliders.get() : nullptr;
    }
    if (name == "mesh_colliders") {
        stride = sizeof(HairMeshColliderGPU);
        return buffers ? buffers->meshColliders.get() : nullptr;
    }
    if (name == "mesh_vertices") {
        stride = sizeof(HairMeshVertexGPU);
        return buffers ? buffers->meshVertices.get() : nullptr;
    }
    if (name == "mesh_triangles") {
        stride = sizeof(HairMeshTriangleGPU);
        return buffers ? buffers->meshTriangles.get() : nullptr;
    }
    if (name == "mesh_skinned") {
        stride = 4u * sizeof(float);
        return buffers ? buffers->meshSkinned.get() : nullptr;
    }
    if (name == "mesh_fields") {
        stride = 2u * sizeof(std::uint32_t);
        return buffers ? buffers->meshFields.get() : nullptr;
    }
    // Stage 4 M2: the collective grids' cells (the local air field in their fluid channels) and their state rows.
    if (name == "sim_grid") {
        stride = HAIR_GRID_CHANNELS * sizeof(std::uint32_t);
        return buffers ? buffers->simGrid.get() : nullptr;
    }
    if (name == "grid_state") {
        stride = sizeof(HairGridStateGPU);
        return buffers ? buffers->gridState.get() : nullptr;
    }
    stride = 0u;
    return nullptr;
}

bool HairRuntime::DumpBuffer(const std::string& buffer, const std::string& path, std::uint32_t rows, std::string& error)
{
    std::scoped_lock lock(m_state->mutex);
    std::size_t stride = 0u;
    m_state->DumpTarget(buffer, stride);
    if (stride == 0u) {
        error = "unknown buffer '" + buffer +
            "': expected pool_vertices, visible_clusters, guide_points, instances, clusters, strands, guide_bindings, sim_trace, sim_grid or grid_state";
        return false;
    }
    m_state->dumpRequests.push_back({ buffer, path, rows });
    return true;
}

// Reads every requested buffer back after this frame and writes each to its file.
void HairRuntime::State::RequestDumps(const std::shared_ptr<State>& self, std::uint64_t frameNumber)
{
    auto* readbacks = br::GetReadbackCaptureService();
    for (auto& request : std::exchange(dumpRequests, {})) {
        std::size_t stride = 0u;
        org::Buffer* buffer = DumpTarget(request.buffer, stride);
        if (!readbacks || !buffer) {
            ++dumpsFailed;
            continue;
        }
        ++dumpsInFlight;
        readbacks->RequestReadbackCaptureAfterGraph(buffer, {},
            [state = std::weak_ptr<State>(self), request, stride, frameNumber](br::ReadbackCaptureResult&& result) {
                std::size_t bytes = result.data.size();
                if (request.rows != 0u) bytes = (std::min)(bytes, static_cast<std::size_t>(request.rows) * stride);
                std::ofstream file(request.path, std::ios::binary | std::ios::trunc);
                file.write(reinterpret_cast<const char*>(&frameNumber), sizeof(frameNumber));
                file.write(reinterpret_cast<const char*>(result.data.data()), static_cast<std::streamsize>(bytes));
                const bool written = bytes != 0u && static_cast<bool>(file);
                if (written) {
                    spdlog::info("Hair: wrote {} bytes of {} after frame {} to '{}'", bytes, request.buffer, frameNumber, request.path);
                } else {
                    spdlog::error("Hair: cannot write {} to '{}'", request.buffer, request.path);
                }
                if (const auto locked = state.lock()) {
                    std::scoped_lock lock(locked->mutex);
                    --locked->dumpsInFlight;
                    ++(written ? locked->dumpsWritten : locked->dumpsFailed);
                }
            });
    }
}

void HairRuntime::SetContinuousCounters(bool enabled)
{
    std::scoped_lock lock(m_state->mutex);
    m_state->continuousCounters = enabled;
    if (!enabled) m_state->counterHistory.clear();
}

// Scene thread, inside Renderer::Update. Finds each pending instance's entity by name.
void HairRuntime::State::ResolvePendingInstances(Scene& scene)
{
    for (auto& instance : instances) {
        if (instance.info.state != HairInstanceState::Pending) continue;
        const auto fail = [&](std::string message) {
            instance.info.state = HairInstanceState::Failed;
            instance.info.error = std::move(message);
            spdlog::error("Hair: instance {}: {}", instance.info.id, instance.info.error);
        };
        flecs::world world = scene.GetRoot().world();
        flecs::entity named;
        world.each([&](flecs::entity entity, const Components::Name& name) {
            if (!named.is_valid() && name.name == instance.info.entity) named = entity;
        });
        if (!named.is_valid()) {
            fail("no scene entity named '" + instance.info.entity + "'");
            continue;
        }
        flecs::entity target = named.has<Components::MeshInstances>() ? named : flecs::entity();
        if (!target.is_valid()) {
            named.children([&](flecs::entity child) {
                if (!target.is_valid() && child.has<Components::MeshInstances>()) target = child;
            });
        }
        const auto* stableID = target.is_valid() ? target.try_get<Components::StableSceneID>() : nullptr;
        if (!stableID) {
            fail("entity '" + instance.info.entity + "' has no renderable part");
            continue;
        }
        std::shared_ptr<Skeleton> skeleton;
        for (const auto& meshInstance : target.get<Components::MeshInstances>().meshInstances) {
            if (meshInstance && meshInstance->HasSkin()) {
                skeleton = meshInstance->GetSkin();
                break;
            }
        }
        instance.info.mode = HairAttachMode::Rigid;
        if (!instance.info.bone.empty()) {
            if (!skeleton) {
                fail("entity '" + instance.info.entity + "' has no skeleton to find bone '" + instance.info.bone + "' in");
                continue;
            }
            // The glTF importer names a bone "<node name>#node_<index>"; the node name alone is accepted.
            const auto names = skeleton->GetBoneNames();
            const std::string prefix = instance.info.bone + "#";
            const auto found = std::ranges::find_if(names, [&](const std::string& name) {
                return name == instance.info.bone || name.starts_with(prefix);
            });
            if (found == names.end()) {
                std::string known;
                for (std::size_t i = 0u; i < names.size() && i < 8u; ++i) known += (i ? ", '" : "'") + names[i] + "'";
                fail("the skeleton of '" + instance.info.entity + "' has no bone named '" + instance.info.bone + "' (its " +
                    std::to_string(names.size()) + " bones start with " + known + ")");
                continue;
            }
            instance.attachBone = static_cast<std::uint32_t>(found - names.begin());
            instance.info.mode = HairAttachMode::Bone;
        } else if (skeleton && assets[instance.info.asset].hasSkinBindings) {
            instance.info.mode = HairAttachMode::PerRoot;
        }
        if (instance.info.mode != HairAttachMode::Rigid) instance.skeleton = skeleton;
        instance.stableSceneID = stableID->value;
        instance.info.state = HairInstanceState::Attached;
        spdlog::info("Hair: instance {} attached groom {} to '{}' ({})", instance.info.id, instance.info.asset,
            instance.info.entity, ModeName(instance.info.mode));
    }
    // The entities colliders follow, by name, as above (one found later is used from then on): an instance's body (its `body`
    // colliders) and (step S11d) each collider's own entity, and the scene's colliders' (with their skeleton, for a bone).
    const auto findTarget = [&](const std::string& wanted) {
        flecs::world world = scene.GetRoot().world();
        flecs::entity named;
        world.each([&](flecs::entity entity, const Components::Name& name) {
            if (!named.is_valid() && name.name == wanted) named = entity;
        });
        flecs::entity target = named.is_valid() && named.has<Components::MeshInstances>() ? named : flecs::entity();
        if (named.is_valid() && !target.is_valid()) {
            named.children([&](flecs::entity child) {
                if (!target.is_valid() && child.has<Components::MeshInstances>()) target = child;
            });
        }
        return target;
    };
    const auto sceneIDOf = [&](const std::string& wanted) -> std::uint64_t {
        const flecs::entity target = findTarget(wanted);
        const auto* stableID = target.is_valid() ? target.try_get<Components::StableSceneID>() : nullptr;
        return stableID ? stableID->value : 0u;
    };
    for (auto& instance : instances) {
        if (!instance.bodyEntity.empty() && instance.bodySceneID == 0u) {
            instance.bodySceneID = sceneIDOf(instance.bodyEntity);
            if (instance.bodySceneID != 0u) spdlog::info("Hair: instance {}'s body colliders follow '{}'", instance.info.id, instance.bodyEntity);
        }
        instance.colliderSceneIDs.resize(instance.colliders.size(), 0u);
        for (std::size_t c = 0u; c < instance.colliders.size(); ++c) {
            if (!instance.colliders[c].entity.empty() && instance.colliderSceneIDs[c] == 0u) {
                instance.colliderSceneIDs[c] = sceneIDOf(instance.colliders[c].entity);
            }
        }
    }
    for (auto& collider : sceneColliders) {
        if (collider.sceneID != 0u || !collider.error.empty()) continue;
        const flecs::entity target = findTarget(collider.request.entity);
        const auto* stableID = target.is_valid() ? target.try_get<Components::StableSceneID>() : nullptr;
        if (!stableID) continue; // not loaded yet: tried again next update
        collider.sceneID = stableID->value;
        if (collider.request.bone != HAIR_INVALID_INDEX) {
            for (const auto& meshInstance : target.get<Components::MeshInstances>().meshInstances) {
                if (meshInstance && meshInstance->HasSkin()) {
                    collider.skeleton = meshInstance->GetSkin();
                    break;
                }
            }
            if (!collider.skeleton) {
                collider.error = "entity '" + collider.request.entity + "' has no skeleton for bone " + std::to_string(collider.request.bone);
                spdlog::error("Hair: scene collider: {}", collider.error);
            }
        }
    }
    // Step S8a: the mesh fields' entities, by name, and the collision proxies of their meshes (merged into one mesh).
    for (auto& fieldPointer : fields) {
        if (!fieldPointer || fieldPointer->mesh || !fieldPointer->error.empty()) continue;
        auto& collider = *fieldPointer;
        const flecs::entity target = findTarget(collider.request.entity);
        const auto* stableID = target.is_valid() ? target.try_get<Components::StableSceneID>() : nullptr;
        if (!stableID) continue; // not loaded yet: tried again next update
        std::vector<Float3> positions;
        std::vector<std::uint32_t> indices;
        std::vector<std::array<std::uint32_t, 4>> joints;
        std::vector<std::array<float, 4>> weights;
        std::shared_ptr<Skeleton> skeleton;
        std::size_t proxies = 0u;
        bool skinnedProxies = true;
        for (const auto& meshInstance : target.get<Components::MeshInstances>().meshInstances) {
            if (!meshInstance) continue;
            const auto proxy = br::extensions::FindMeshCollisionProxy(meshInstance->GetMesh());
            if (!proxy) continue;
            ++proxies;
            if (meshInstance->HasSkin() && !skeleton) skeleton = meshInstance->GetSkin();
            const auto first = static_cast<std::uint32_t>(positions.size());
            for (const auto& p : proxy->positions) positions.push_back({ p[0], p[1], p[2] });
            for (const std::uint32_t index : proxy->indices) indices.push_back(first + index);
            skinnedProxies = skinnedProxies && proxy->joints.size() == proxy->positions.size();
            for (std::size_t v = 0u; v < proxy->positions.size(); ++v) {
                joints.push_back(v < proxy->joints.size() ? proxy->joints[v] : std::array<std::uint32_t, 4>{});
                weights.push_back(v < proxy->weights.size() ? proxy->weights[v] : std::array<float, 4>{ 1.0f, 0.0f, 0.0f, 0.0f });
            }
            collider.sourceTriangles += proxy->sourceTriangleCount;
        }
        if (proxies == 0u) {
            collider.error = "entity '" + collider.request.entity +
                "' has no mesh with a collision proxy (hair.mesh_proxy must name its model's file before the model is loaded)";
            spdlog::error("Hair: mesh field {}: {}", collider.row, collider.error);
            continue;
        }
        auto mesh = std::make_shared<MeshFieldMesh>(MakeMeshFieldMesh(positions, indices,
            skinnedProxies ? std::span<const std::array<std::uint32_t, 4>>(joints) : std::span<const std::array<std::uint32_t, 4>>(),
            skinnedProxies ? std::span<const std::array<float, 4>>(weights) : std::span<const std::array<float, 4>>()));
        if (mesh->TriangleCount() == 0u || mesh->TriangleCount() > HAIR_MESH_MAX_TRIANGLES) {
            collider.error = "the collision proxy of '" + collider.request.entity + "' has " + std::to_string(mesh->TriangleCount()) +
                " triangles (1 to " + std::to_string(HAIR_MESH_MAX_TRIANGLES) + ")";
            spdlog::error("Hair: mesh field {}: {}", collider.row, collider.error);
            continue;
        }
        collider.sceneID = stableID->value;
        collider.skeleton = skinnedProxies ? skeleton : nullptr;
        collider.mesh = std::move(mesh);
        spdlog::info("Hair: mesh field {} is '{}': {} triangles ({} in the source), {} open edges{}", collider.row,
            collider.request.entity, collider.mesh->TriangleCount(), collider.sourceTriangles, collider.mesh->boundaryEdges,
            collider.skeleton ? ", skinned" : "");
    }
}

void HairRuntime::State::CreateBuffers()
{
    auto created = std::make_shared<HairGpuBuffers>();
    std::uint64_t bytes = 0u;
    const auto make = [&](BufferId id, std::uint32_t rows, std::size_t stride, bool unorderedAccess, const char* name) {
        bytes += static_cast<std::uint64_t>(rows) * stride;
        bufferUse[id] = HairBufferUse{ name, static_cast<std::uint32_t>(stride), rows, 0u, 0u };
        return MakeBuffer(rows, stride, unorderedAccess, name);
    };
    created->clusters = make(kBufferClusters, capacities.clusters, sizeof(HairClusterHeader), false, "Hair.Clusters");
    created->aggregates = make(kBufferAggregates, capacities.clusters, sizeof(HairClusterAggregate), false, "Hair.ClusterAggregates");
    created->strands = make(kBufferStrands, capacities.strands, sizeof(HairStrandRecord), false, "Hair.Strands");
    created->rootBindings = make(kBufferRootBindings, capacities.strands, sizeof(HairRootBinding), false, "Hair.RootBindings");
    created->guideBindings = make(kBufferGuideBindings, capacities.guides, sizeof(HairGuideBinding), false, "Hair.GuideBindings");
    created->guideStrandIndices =
        make(kBufferGuideStrandIndices, capacities.guides, sizeof(std::uint32_t), false, "Hair.GuideStrandIndices");
    created->points = make(kBufferPoints, capacities.points, sizeof(HairPackedPoint), false, "Hair.Points");
    created->instances = make(kBufferInstances, capacities.instances, sizeof(HairInstanceGPU), false, "Hair.Instances");
    created->frameState = make(kBufferFrameState, 1u, sizeof(HairFrameGPU), false, "Hair.FrameState");
    created->rootCheckList = make(kBufferRootCheckList, HAIR_ROOT_CHECK_CAPACITY, sizeof(HairRootCheckSample), false, "Hair.RootCheckList");
    created->rootCheck = make(kBufferRootCheck, HAIR_ROOT_CHECK_CAPACITY, sizeof(HairRootFramePair), true, "Hair.RootCheck");
    created->counters = make(kBufferCounters, HAIR_COUNTER_COUNT, sizeof(std::uint32_t), true, "Hair.Counters");
    created->visibleClusters =
        make(kBufferVisibleClusters, capacities.visibleClusters, sizeof(HairVisibleCluster), true, "Hair.VisibleClusters");
    created->poolVertices = make(kBufferPoolVertices, capacities.poolVertices, sizeof(HairPoolVertex), true, "Hair.PoolVertices");
    created->poolSegmentIds = make(kBufferPoolSegmentIds, capacities.poolVertices, sizeof(std::uint32_t), true, "Hair.PoolSegmentIds");
    created->poolColors = make(kBufferPoolColors, capacities.poolVertices, 2u * sizeof(std::uint32_t), true, "Hair.PoolColors");
    created->shadeList = make(kBufferShadeList, capacities.poolVertices, sizeof(std::uint32_t), true, "Hair.ShadeList");
    created->probe = make(kBufferProbe, HAIR_PROBE_HEADER_WORDS + HAIR_PROBE_ROW_CAPACITY * HAIR_PROBE_ROW_WORDS,
        sizeof(std::uint32_t), true, "Hair.Probe");
    created->guidePointRanges = make(kBufferGuidePointRanges, capacities.guides, sizeof(HairGuidePointRange), false, "Hair.GuidePointRanges");
    created->guidePoints = make(kBufferGuidePoints, capacities.guidePoints, sizeof(HairGuidePoint), true, "Hair.GuidePoints");
    // Step S11d: the scene's colliders, their states (the collider pass writes them) and the instances' lists.
    created->sceneColliders = make(kBufferSceneColliders, capacities.sceneColliders, sizeof(HairSceneColliderGPU), false, "Hair.SceneColliders");
    created->colliders = make(kBufferColliders, capacities.sceneColliders, sizeof(HairColliderStateGPU), true, "Hair.ColliderStates");
    created->colliderLists = make(kBufferColliderLists, capacities.instances * HAIR_MAX_COLLIDERS_PER_INSTANCE, sizeof(std::uint32_t), false,
        "Hair.ColliderLists");
    created->simFrame = make(kBufferSimFrame, 1u, sizeof(HairSimFrameGPU), false, "Hair.SimFrame");
    created->simMetrics =
        make(kBufferSimMetrics, capacities.instances * HAIR_SIM_METRIC_COUNT, sizeof(std::uint32_t), true, "Hair.SimMetrics");
    created->simPrevious = make(kBufferSimPrevious, capacities.instances + capacities.colliderEntities, sizeof(XMFLOAT4X4), false, "Hair.SimPrevious");
    created->simScratch = make(kBufferSimScratch, capacities.simScratchRows * kSimScratchStride, 4u * sizeof(float), true, "Hair.SimScratch");
    created->guideFrames = make(kBufferGuideFrames, capacities.guidePoints * 2u, 4u * sizeof(float), true, "Hair.GuideFrames");
    created->guideRodRest = make(kBufferGuideRodRest, capacities.guideRest, sizeof(HairGuideRodRest), false, "Hair.GuideRodRest");
    created->guideDebug = make(kBufferGuideDebug, capacities.guides, 4u * sizeof(float), true, "Hair.GuideDebug");
    // Step S17e: its second half holds the fast solver's rest rows (HairSimFrameGPU::fastRestRows).
    created->guideRestPoints = make(kBufferGuideRestPoints, 2u * capacities.guideRest, 4u * sizeof(float), false, "Hair.GuideRestPoints");
    created->guideMetric = make(kBufferGuideMetric, capacities.guides, sizeof(float), false, "Hair.GuideMetric");
    created->simGroups = make(kBufferSimGroups, capacities.simGroups, sizeof(HairSimGroup), false, "Hair.SimGroups");
    created->guideConstraints = make(kBufferGuideConstraints, capacities.guides, sizeof(HairGuideConstraint), false, "Hair.GuideConstraints");
    created->ties = make(kBufferTies, capacities.ties, sizeof(HairTie), false, "Hair.Ties");
    created->simGrid = make(kBufferSimGrid, capacities.gridCells * HAIR_GRID_CHANNELS, sizeof(std::uint32_t), true, "Hair.SimGrid");
    created->gridState = make(kBufferGridState, capacities.instances, sizeof(HairGridStateGPU), true, "Hair.GridState");
    created->gridAir = make(kBufferGridAir, capacities.gridCells, sizeof(float), true, "Hair.GridAir"); // stage 4 M1
    created->airWork = make(kBufferAirWork, 2u * (std::min)(capacities.airCells, capacities.gridCells), 4u * sizeof(float), true, "Hair.AirWork"); // stage 4 M2
    // Step S10b, guide contacts.
    created->contacts = make(kBufferContacts, capacities.contactRows * HAIR_CONTACT_SLOTS * 2u, 4u * sizeof(float), true, "Hair.Contacts");
    created->contactLoad = make(kBufferContactLoad, capacities.contactRows * 2u, 4u * sizeof(std::int32_t), true, "Hair.ContactLoad");
    created->contactHeads = make(kBufferContactHeads, capacities.contactBuckets + 1u, sizeof(std::uint32_t), true, "Hair.ContactHeads");
    created->contactNodes = make(kBufferContactNodes, capacities.contactNodes, 4u * sizeof(std::uint32_t), true, "Hair.ContactNodes");
    created->guideContactRadii = make(kBufferGuideContactRadii, capacities.guides, sizeof(float), false, "Hair.GuideContactRadii");
    // Step S11e: the covers' pin masks (hair.cover), a guide's by rank from HairInstanceGPU::coverPinBase.
    created->coverPins = make(kBufferCoverPins, capacities.coverGuides, 2u * sizeof(std::uint32_t), true, "Hair.CoverPins");
    // Step S15a: the split kernels' state.
    const std::uint32_t splitRows = capacities.splitGuides + 1u; // (and a trash row)
    created->splitThreads = make(kBufferSplitThreads, splitRows * HAIR_SPLIT_THREAD_WORDS, sizeof(std::uint32_t), true, "Hair.SplitThreads");
    created->splitThreads3 = make(kBufferSplitThreads3, splitRows * 2u, 3u * sizeof(float), true, "Hair.SplitThreads3");
    created->splitRounds = make(kBufferSplitRounds, 4u, sizeof(std::uint32_t), true, "Hair.SplitRounds");
    created->splitArgs0 = make(kBufferSplitArgs0, HAIR_SPLIT_ARGS_WORDS, sizeof(std::uint32_t), true, "Hair.SplitArgs0");
    created->splitArgs1 = make(kBufferSplitArgs1, HAIR_SPLIT_ARGS_WORDS, sizeof(std::uint32_t), true, "Hair.SplitArgs1");
    created->splitLists = make(kBufferSplitLists, 6u * (capacities.splitGuides / 64u), sizeof(std::uint32_t), true, "Hair.SplitLists");
    created->splitGroups = make(kBufferSplitGroups, capacities.splitGuides / 64u * HAIR_SPLIT_RECORD_WORDS(64u), sizeof(std::uint32_t), true, "Hair.SplitGroups");
    // Step S16c: the team kernel's guide order (HAIR_ORDER_WORDS: 8 MB at 1,048,576 guide rows).
    created->simOrder = make(kBufferSimOrder, HAIR_ORDER_WORDS(capacities.guidePoints), sizeof(std::uint32_t), true, "Hair.SimOrder");
    created->simTrace = make(kBufferSimTrace, 4u * HAIR_SIM_TRACE_ROWS, sizeof(std::uint32_t), true, "Hair.SimTrace");
    created->volumes = make(kBufferVolumes, capacities.instances, sizeof(HairVolumeGPU), false, "Hair.Volumes");
    created->volumeVoxels = make(kBufferVolumeVoxels, capacities.volumeVoxels, sizeof(std::uint32_t), true, "Hair.VolumeVoxels");
    created->scatterTables = make(kBufferScatterTables, capacities.instances * HAIR_SCATTER_TABLE_ROWS, sizeof(HairScatterRow), false,
        "Hair.ScatterTables");
    created->shadowClusters =
        make(kBufferShadowClusters, capacities.shadowClusters, sizeof(HairVisibleCluster), true, "Hair.ShadowClusters");
    created->shadowClusterMasks =
        make(kBufferShadowClusterMasks, capacities.shadowClusters, sizeof(std::uint32_t), true, "Hair.ShadowClusterMasks");
    created->shadowPoolVertices =
        make(kBufferShadowPoolVertices, capacities.shadowPoolVertices, sizeof(HairPoolVertex), true, "Hair.ShadowPoolVertices");
    created->shadowPoolSegmentIds =
        make(kBufferShadowPoolSegmentIds, capacities.shadowPoolVertices, sizeof(std::uint32_t), true, "Hair.ShadowPoolSegmentIds");
    created->rasterItems = make(kBufferRasterItems, capacities.rasterItems, sizeof(std::uint32_t), true, "Hair.RasterItems");
    created->poolLate = make(kBufferPoolLate, capacities.poolVertices, sizeof(std::uint32_t), true, "Hair.PoolLate");
    created->rasterArgs = make(kBufferRasterArgs, 4u, sizeof(std::uint32_t), true, "Hair.RasterArgs");
    created->clusterSeen = make(kBufferClusterSeen, capacities.clusterStamps * HAIR_CLUSTER_STATE_WORDS, sizeof(std::uint32_t), true, "Hair.ClusterState");
    // Step S8a: the mesh colliders.
    created->meshColliders = make(kBufferMeshColliders, capacities.meshFields, sizeof(HairMeshColliderGPU), false, "Hair.MeshColliders");
    created->meshVertices = make(kBufferMeshVertices, capacities.meshVertices, sizeof(HairMeshVertexGPU), false, "Hair.MeshVertices");
    created->meshTriangles = make(kBufferMeshTriangles, capacities.meshTriangles, sizeof(HairMeshTriangleGPU), false, "Hair.MeshTriangles");
    created->meshSkinned = make(kBufferMeshSkinned, 2u * capacities.meshVertices, 4u * sizeof(float), true, "Hair.MeshSkinned");
    created->meshFields = make(kBufferMeshFields, capacities.meshFieldCells, 2u * sizeof(std::uint32_t), true, "Hair.MeshFields");
    created->meshScratchA = make(kBufferMeshScratchA, capacities.meshScratchCells, sizeof(std::uint32_t), true, "Hair.MeshScratchA");
    created->meshScratchB = make(kBufferMeshScratchB, capacities.meshScratchCells, sizeof(std::uint32_t), true, "Hair.MeshScratchB");
    buffers = std::move(created);
    bufferBytes = bytes;
    spdlog::info("Hair: created the pooled GPU buffers, {:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

// The hair visibility target is as large as the opaque visibility buffer it is tested against. At a new size the whole
// buffer set is replaced by a copy holding the new target, so the passes declare again.
void HairRuntime::State::EnsureVisibilityTarget(std::uint32_t width, std::uint32_t height, bool layered)
{
    // The layered path's textures are made the first time the path is used, and kept.
    if (width == 0u || height == 0u || (buffers->visibility && buffers->visibilityWidth == width && buffers->visibilityHeight == height &&
        (!layered || buffers->layer1))) {
        return;
    }
    layered = layered || buffers->layer1;
    org::TextureDescription description;
    description.channels = 2;
    description.format = rhi::Format::R32G32_UInt; // read and written as one uint64_t, as the opaque visibility buffer
    description.hasSRV = description.hasUAV = description.hasNonShaderVisibleUAV = true;
    description.imageDimensions.emplace_back(width, height, 0, 0);
    auto replaced = std::make_shared<HairGpuBuffers>(*buffers);
    replaced->visibility = org::PixelBuffer::CreateShared(description);
    replaced->visibility->SetName("Hair.Visibility");
    description.channels = 1;
    description.format = rhi::Format::R32_UInt;
    replaced->coverage = org::PixelBuffer::CreateShared(description);
    replaced->coverage->SetName("Hair.Coverage");
    replaced->layer1 = replaced->layer2 = replaced->compositeInfo = replaced->reactiveMask = nullptr;
    replaced->coverageFar = replaced->occlusion = replaced->splitGuess = replaced->occlusionCoarse = replaced->tileFlags = nullptr;
    replaced->occlusionHint = nullptr;
    if (layered) {
        description.channels = 2;
        description.format = rhi::Format::R32G32_UInt;
        replaced->layer1 = org::PixelBuffer::CreateShared(description);
        replaced->layer1->SetName("Hair.Layer1");
        replaced->layer2 = org::PixelBuffer::CreateShared(description);
        replaced->layer2->SetName("Hair.Layer2");
        description.format = rhi::Format::R8G8_UNorm;
        replaced->compositeInfo = org::PixelBuffer::CreateShared(description);
        replaced->compositeInfo->SetName("Hair.CompositeInfo");
        description.channels = 1;
        description.format = rhi::Format::R8_UNorm;
        replaced->reactiveMask = org::PixelBuffer::CreateShared(description);
        replaced->reactiveMask->SetName("Hair.ReactiveMask");
        // The culled rasterizer's.
        description.format = rhi::Format::R32_UInt;
        replaced->coverageFar = org::PixelBuffer::CreateShared(description);
        replaced->coverageFar->SetName("Hair.CoverageFar");
        replaced->splitGuess = org::PixelBuffer::CreateShared(description);
        replaced->splitGuess->SetName("Hair.SplitGuess");
        description.channels = 2;
        description.format = rhi::Format::R32G32_UInt;
        replaced->occlusion = org::PixelBuffer::CreateShared(description);
        replaced->occlusion->SetName("Hair.Occlusion");
        description.channels = 1;
        description.format = rhi::Format::R32_UInt;
        description.imageDimensions.clear();
        description.imageDimensions.emplace_back((width + HAIR_RASTER_TILE_SIZE - 1u) / HAIR_RASTER_TILE_SIZE,
            (height + HAIR_RASTER_TILE_SIZE - 1u) / HAIR_RASTER_TILE_SIZE, 0, 0);
        replaced->occlusionCoarse = org::PixelBuffer::CreateShared(description);
        replaced->occlusionCoarse->SetName("Hair.OcclusionCoarse");
        replaced->tileFlags = org::PixelBuffer::CreateShared(description);
        replaced->tileFlags->SetName("Hair.TileFlags");
        replaced->occlusionHint = org::PixelBuffer::CreateShared(description);
        replaced->occlusionHint->SetName("Hair.OcclusionHint");
    }
    replaced->visibilityWidth = width;
    replaced->visibilityHeight = height;
    buffers = std::move(replaced);
    spdlog::info("Hair: made the hair visibility target{}, {}x{}", layered ? " and the layered path's targets" : "", width, height);
}

void HairRuntime::State::UploadAsset(Asset& asset, const HairUpload& upload)
{
    const BuiltGroom& groom = asset.groom;
    std::uint64_t bytes = 0u;
    const auto rows = [&](const std::shared_ptr<org::Buffer>& buffer, std::uint32_t firstRow, const auto& array) {
        if (array.empty()) return;
        UploadRows(upload, buffer, firstRow, array.data(), array.size(), sizeof(array[0]));
        bytes += array.size() * sizeof(array[0]);
    };
    rows(buffers->clusters, asset.clusterBase, groom.clusters);
    rows(buffers->aggregates, asset.clusterBase, groom.aggregates);
    rows(buffers->strands, asset.strandBase, groom.strands);
    rows(buffers->rootBindings, asset.strandBase, groom.rootBindings);
    rows(buffers->guideBindings, asset.guideBase, groom.guideBindings);
    rows(buffers->guideStrandIndices, asset.guideBase, groom.guideStrandIndices);
    rows(buffers->guidePointRanges, asset.guideBase, asset.guidePointRanges);
    rows(buffers->points, asset.pointBase, groom.points);
    {
        // Stage 4 M3: on the GPU a row's `mass` holds its fibre alignment (the mass factor is already in Hair.GuideRestPoints' w,
        // and no shader reads it; HairGPUTypes.h).
        // Step S10a: as two halves (f16), the alignment low and the row's guide's drag exposure high (HairRodRestAlignment,
        // HairRodRestExposure in hairCommon.hlsli).
        std::vector<HairGuideRodRest> rodRest = groom.guideRodRest;
        for (std::size_t rank = 0; rank < asset.guidePointRanges.size(); ++rank) {
            const HairGuidePointRange range = asset.guidePointRanges[rank];
            const float exposure = rank < asset.exposure.guideExposure.size() ? asset.exposure.guideExposure[rank] : 1.0f;
            for (std::uint32_t k = 0u; k < range.count; ++k) {
                const std::size_t i = range.offset + k;
                if (i >= rodRest.size()) break;
                const float alignment = i < asset.guideAlignment.size() ? asset.guideAlignment[i] : 1.0f;
                const std::uint32_t packed = static_cast<std::uint32_t>(HairFloatToHalf(alignment)) | (static_cast<std::uint32_t>(HairFloatToHalf(exposure)) << 16u);
                std::memcpy(&rodRest[i].mass, &packed, sizeof(packed));
            }
        }
        rows(buffers->guideRodRest, asset.guideRestBase, rodRest);
    }
    rows(buffers->guideConstraints, asset.guideBase, groom.guideConstraints); // step S7
    rows(buffers->ties, asset.tieBase, groom.ties);
    {
        std::vector<XMFLOAT4> restPoints(groom.guideRestPoints.size());
        // w: the fibre length the row stands for (step S5's grid).
        for (std::size_t i = 0; i < restPoints.size(); ++i) {
            restPoints[i] = XMFLOAT4(groom.guideRestPoints[i].x, groom.guideRestPoints[i].y, groom.guideRestPoints[i].z,
                i < asset.guideFibre.size() ? asset.guideFibre[i] : 0.0f);
        }
        rows(buffers->guideRestPoints, asset.guideRestBase, restPoints);
        // Step S17e: the fast solver's rest rows (ApplyFastRest), in the buffer's second half: xyz its multipliers, w its stiffness.
        std::vector<XMFLOAT4> fastRows(asset.fastBend.size());
        for (std::size_t i = 0; i < fastRows.size(); ++i) {
            fastRows[i] = XMFLOAT4(asset.fastBend[i].x, asset.fastBend[i].y, asset.fastBend[i].z, i < asset.fastStiffness.size() ? asset.fastStiffness[i] : 1.0f);
        }
        rows(buffers->guideRestPoints, capacities.guideRest + asset.guideRestBase, fastRows);
    }
    rows(buffers->guideContactRadii, asset.guideBase, asset.guideContactRadius); // step S10b
    asset.uploaded = true;
    asset.guideMetricUploaded = false;
    assetBytesUploaded += bytes;
    spdlog::info("Hair: uploaded groom '{}', {} bytes", asset.source, bytes);
}

void HairRuntime::State::RequestCounterReadback(const std::shared_ptr<State>& self, const HairFrameInputs& inputs, bool selected)
{
    auto* readbacks = br::GetReadbackCaptureService();
    if (!readbacks) return;
    counterReadbackWanted = false;
    counterReadbackInFlight = true;
    HairGpuCounters request;
    request.frame = inputs.frameNumber;
    request.cpuEvaluateDispatches = evaluateDispatches;
    request.cameraPosition = inputs.cameraPosition;
    request.selected = selected;
    readbacks->RequestReadbackCaptureAfterGraph(buffers->counters.get(), {},
        [state = std::weak_ptr<State>(self), request, visibleCapacity = capacities.visibleClusters,
            poolCapacity = capacities.poolVertices, shadowClusterCapacity = capacities.shadowClusters,
            shadowPoolCapacity = capacities.shadowPoolVertices](br::ReadbackCaptureResult&& result) {
            const auto locked = state.lock();
            if (!locked) return;
            std::scoped_lock lock(locked->mutex);
            locked->counterReadbackInFlight = false;
            std::uint32_t rows[HAIR_COUNTER_COUNT];
            if (result.data.size() < sizeof(rows)) return;
            std::memcpy(rows, result.data.data(), sizeof(rows));
            HairGpuCounters counters = request;
            counters.valid = true;
            counters.evaluateDispatches = rows[HAIR_COUNTER_EVALUATE_DISPATCHES];
            counters.staleGuidesDrawn = rows[HAIR_COUNTER_STALE_GUIDES_DRAWN];
            counters.unseenStrandsDrawn = rows[HAIR_COUNTER_UNSEEN_STRANDS_DRAWN];
            counters.clustersTested = rows[HAIR_COUNTER_CLUSTERS_TESTED];
            // The two allocators run past their capacities when clusters are dropped.
            counters.clustersVisible = (std::min)(rows[HAIR_COUNTER_CLUSTERS_VISIBLE], visibleCapacity);
            for (std::uint32_t word = 0u; word < HAIR_COUNTER_INSTANCE_MASK_WORDS; ++word) {
                counters.instancesVisible += static_cast<std::uint32_t>(std::popcount(rows[HAIR_COUNTER_INSTANCE_MASK_FIRST + word]));
            }
            counters.strandsSelected = rows[HAIR_COUNTER_STRANDS_SELECTED];
            counters.segmentsSelected = rows[HAIR_COUNTER_SEGMENTS_SELECTED];
            counters.poolVertices = (std::min)(rows[HAIR_COUNTER_POOL_VERTICES], poolCapacity);
            counters.overflowClusters = rows[HAIR_COUNTER_OVERFLOW_CLUSTERS];
            counters.poolDemand = rows[HAIR_COUNTER_POOL_DEMAND];
            if (counters.poolDemand > poolCapacity) {
                const std::uint32_t slack = rows[HAIR_COUNTER_POOL_SLACK];
                counters.poolBudget = slack < poolCapacity ? static_cast<float>(poolCapacity - slack) / static_cast<float>(counters.poolDemand) : 0.0f;
            }
            counters.pixelsCovered = rows[HAIR_COUNTER_PIXELS_COVERED];
            counters.coverageSum = static_cast<float>(rows[HAIR_COUNTER_COVERAGE_SUM]) / HAIR_COVERAGE_COUNTER_UNIT;
            counters.segmentsDrawn = rows[HAIR_COUNTER_SEGMENTS_DRAWN];
            counters.pixelsWritten = rows[HAIR_COUNTER_PIXELS_WRITTEN];
            counters.pixelsOccluded = rows[HAIR_COUNTER_PIXELS_OCCLUDED];
            counters.segmentsCapped = rows[HAIR_COUNTER_SEGMENTS_CAPPED];
            counters.pixelsResolved = rows[HAIR_COUNTER_PIXELS_RESOLVED];
            counters.layerRejected = rows[HAIR_COUNTER_LAYER_REJECTED];
            counters.coverageSkipped = rows[HAIR_COUNTER_COVERAGE_SKIPPED];
            for (std::uint32_t layer = 0u; layer < HAIR_LAYER_COUNT; ++layer) {
                counters.layerPixels[layer] = rows[HAIR_COUNTER_LAYER_PIXELS + layer];
            }
            counters.remainderPixels = rows[HAIR_COUNTER_REMAINDER_PIXELS];
            counters.remainderAlpha = static_cast<float>(rows[HAIR_COUNTER_REMAINDER_ALPHA]) / HAIR_ALPHA_COUNTER_UNIT;
            counters.alphaSum = static_cast<float>(rows[HAIR_COUNTER_ALPHA_SUM]) / HAIR_ALPHA_COUNTER_UNIT;
            counters.depthPixels = rows[HAIR_COUNTER_DEPTH_PIXELS];
            counters.shadeList = rows[HAIR_COUNTER_SHADE_LIST];
            counters.shadedVertices = rows[HAIR_COUNTER_SHADED_VERTICES];
            counters.shadowLookups = rows[HAIR_COUNTER_SHADOW_LOOKUPS];
            counters.shadowCoarser = rows[HAIR_COUNTER_SHADOW_COARSER];
            counters.shadowMissing = rows[HAIR_COUNTER_SHADOW_MISSING];
            counters.shadowCleared = rows[HAIR_COUNTER_SHADOW_CLEARED];
            counters.volumeSegments = rows[HAIR_COUNTER_VOLUME_SEGMENTS];
            counters.volumeDeposits = rows[HAIR_COUNTER_VOLUME_DEPOSITS];
            counters.volumeOutside = rows[HAIR_COUNTER_VOLUME_OUTSIDE];
            counters.clustersReduced = rows[HAIR_COUNTER_CLUSTERS_REDUCED];
            counters.rasterItems = rows[HAIR_COUNTER_RASTER_ITEMS];
            counters.rasterItemsOverflow = rows[HAIR_COUNTER_RASTER_ITEMS_OVERFLOW];
            counters.chunks = rows[HAIR_COUNTER_CHUNKS];
            counters.chunksLate = rows[HAIR_COUNTER_CHUNKS_LATE];
            counters.chunksLateDrawn = rows[HAIR_COUNTER_CHUNKS_LATE_DRAWN];
            counters.pixelsTested = rows[HAIR_COUNTER_PIXELS_TESTED];
            counters.coverageAdds = rows[HAIR_COUNTER_COVERAGE_ADDS];
            counters.hiddenWrites = rows[HAIR_COUNTER_HIDDEN_WRITES];
            counters.pixelsSaturated = rows[HAIR_COUNTER_PIXELS_SATURATED];
            counters.latePixelsWritten = rows[HAIR_COUNTER_LATE_PIXELS_WRITTEN];
            counters.hairTiles = rows[HAIR_COUNTER_HAIR_TILES];
            counters.clustersUnseen = rows[HAIR_COUNTER_CLUSTERS_UNSEEN];
            counters.waveIterations = rows[HAIR_COUNTER_WAVE_ITERATIONS];
            counters.volumeVertices = rows[HAIR_COUNTER_VOLUME_VERTICES];
            counters.volumeMarches = rows[HAIR_COUNTER_VOLUME_MARCHES];
            counters.volumeSteps = rows[HAIR_COUNTER_VOLUME_STEPS];
            counters.shadowClustersTested = rows[HAIR_COUNTER_SHADOW_CLUSTERS_TESTED];
            counters.shadowClusters = (std::min)(rows[HAIR_COUNTER_SHADOW_CLUSTERS], shadowClusterCapacity);
            counters.shadowStrands = rows[HAIR_COUNTER_SHADOW_STRANDS];
            counters.shadowSegments = rows[HAIR_COUNTER_SHADOW_SEGMENTS];
            counters.shadowPoolVertices = (std::min)(rows[HAIR_COUNTER_SHADOW_POOL_VERTICES], shadowPoolCapacity);
            counters.shadowOverflow = rows[HAIR_COUNTER_SHADOW_OVERFLOW];
            counters.shadowUnseenStrands = rows[HAIR_COUNTER_SHADOW_UNSEEN_STRANDS];
            counters.shadowStaleGuides = rows[HAIR_COUNTER_SHADOW_STALE_GUIDES];
            counters.shadowSegmentsDrawn = rows[HAIR_COUNTER_SHADOW_SEGMENTS_DRAWN];
            counters.shadowTexelsCovered = rows[HAIR_COUNTER_SHADOW_TEXELS_COVERED];
            counters.shadowTexelsWritten = rows[HAIR_COUNTER_SHADOW_TEXELS_WRITTEN];
            counters.shadowSegmentsCapped = rows[HAIR_COUNTER_SHADOW_SEGMENTS_CAPPED];
            counters.shadowPagesAdmitted = rows[HAIR_COUNTER_SHADOW_PAGES_ADMITTED];
            counters.shadowPagesInvalidated = rows[HAIR_COUNTER_SHADOW_PAGES_INVALIDATED];
            counters.shadowClipmapMask = rows[HAIR_COUNTER_SHADOW_CLIPMAP_MASK];
            locked->Use(kBufferShadowClusters, counters.shadowClusters);
            locked->Use(kBufferShadowClusterMasks, counters.shadowClusters);
            locked->Use(kBufferShadowPoolVertices, counters.shadowPoolVertices);
            locked->Use(kBufferShadowPoolSegmentIds, counters.shadowPoolVertices);
            locked->Use(kBufferVisibleClusters, counters.clustersVisible);
            locked->Use(kBufferPoolVertices, counters.poolVertices);
            locked->Use(kBufferPoolSegmentIds, counters.poolVertices);
            locked->Use(kBufferPoolColors, counters.shadedVertices);
            locked->Use(kBufferShadeList, counters.shadeList);
            locked->Use(kBufferRasterItems, (std::min)(counters.rasterItems, locked->capacities.rasterItems));
            locked->Use(kBufferPoolLate, counters.chunks != 0u ? counters.poolVertices : 0u);
            // Readbacks of different frames can be in flight together: keep the newest, and the history in frame order.
            if (!locked->gpuCounters.valid || counters.frame >= locked->gpuCounters.frame) locked->gpuCounters = counters;
            if (!locked->continuousCounters) return;
            auto& history = locked->counterHistory;
            history.insert(std::ranges::upper_bound(history, counters.frame, {}, &HairGpuCounters::frame), counters);
            while (history.size() > kHairCounterHistoryFrames) history.pop_front();
        });
}

// Reads the simulation's metrics back after the frame that wrote them.
void HairRuntime::State::RequestSimMetricsReadback(const std::shared_ptr<State>& self, std::uint64_t frameNumber)
{
    auto* readbacks = br::GetReadbackCaptureService();
    if (!readbacks) return;
    simReadbackWanted = false;
    simReadbackInFlight = true;
    // What the frame's readback cannot tell: each instance's colliders and its simulation level in this frame.
    std::vector<std::pair<std::uint32_t, HairSimMetrics>> measured;
    for (const auto& dispatch : plan.instances) {
        const Instance& instance = instances[dispatch.instanceIndex];
        HairSimMetrics known;
        known.hasColliders = !instance.colliderList.empty(); // step S11d: its list (its own colliders, its mesh fields, the scene's near it)
        known.tieLoadShare = instance.simMetrics.tieLoadShare; // step S12a: kept while the rig sleeps (below)
        known.simLevel = dispatch.simulated != 0u ? instance.simLevel : 0.0f;
        known.targetLevel = instance.simTarget;
        known.coverage = instance.simCoverage;
        known.viewExtent = instance.simViewExtent;
        known.inView = instance.simViewExtent > 0.0f;
        known.holdsRows = instance.guideRowBase != HAIR_INVALID_INDEX;
        known.starved = instance.simStarved;
        known.levelCount = dispatch.guideLevelCount;
        known.gridResolution = instance.gpu.gridResolution;
        known.gridVoxel = instance.gpu.gridVoxel;
        known.gridKilogramsPerUnit = instance.gridKilogramsPerUnit;
        known.airFieldWeight = (instance.gpu.airFieldFlags & HAIR_AIR_FIELD_LIVE) != 0u ? instance.gpu.airFieldWeight : 0.0f; // stage 4 M2
        known.tier = instance.simFarFast ? HAIR_SIM_TIER_FAR : instance.tier;
        known.solver = instance.simSolver; // step S17b
        known.scratchRows = instance.gpu.simScratchBase != HAIR_INVALID_INDEX ? instance.lastScratchRows : 0u;
        measured.emplace_back(dispatch.instanceIndex, known);
    }
    readbacks->RequestReadbackCaptureAfterGraph(buffers->simMetrics.get(), {},
        [state = std::weak_ptr<State>(self), frameNumber, requestGeneration = generation, steps = simStatus.steps,
            measured = std::move(measured)](br::ReadbackCaptureResult&& result) {
            const auto locked = state.lock();
            if (!locked) return;
            std::scoped_lock lock(locked->mutex);
            locked->simReadbackInFlight = false;
            if (requestGeneration != locked->generation) return;
            const auto asFloat = [](std::uint32_t bits) {
                float value;
                std::memcpy(&value, &bits, sizeof(value));
                return value;
            };
            for (const auto& [index, known] : measured) {
                std::uint32_t rows[HAIR_SIM_METRIC_COUNT];
                const std::size_t offset = static_cast<std::size_t>(index) * sizeof(rows);
                if (index >= locked->instances.size() || offset + sizeof(rows) > result.data.size()) continue;
                std::memcpy(rows, result.data.data() + offset, sizeof(rows));
                HairSimMetrics metrics = known;
                const bool hasColliders = known.hasColliders;
                metrics.valid = true;
                metrics.instance = index;
                metrics.frame = frameNumber;
                metrics.steps = steps;
                metrics.guides = rows[HAIR_SIM_METRIC_GUIDES];
                const float guides = static_cast<float>((std::max)(metrics.guides, 1u));
                metrics.stretchMax = asFloat(rows[HAIR_SIM_METRIC_STRETCH_MAX]);
                metrics.stretchMean = static_cast<float>(rows[HAIR_SIM_METRIC_STRETCH_SUM]) * HAIR_SIM_METRIC_STRETCH_UNIT / guides;
                metrics.stretchedGuides = rows[HAIR_SIM_METRIC_STRETCHED_GUIDES];
                metrics.speedMax = asFloat(rows[HAIR_SIM_METRIC_SPEED_MAX]);
                metrics.speedMean = static_cast<float>(rows[HAIR_SIM_METRIC_SPEED_SUM]) * HAIR_SIM_METRIC_SPEED_UNIT / guides;
                metrics.deviationMean = static_cast<float>(rows[HAIR_SIM_METRIC_DEVIATION_SUM]) * HAIR_SIM_METRIC_DEVIATION_UNIT / guides;
                metrics.hasColliders = hasColliders && rows[HAIR_SIM_METRIC_COLLIDER_DISTANCE] != 0xFFFFFFFFu;
                if (metrics.hasColliders) {
                    metrics.colliderDistance = static_cast<float>(static_cast<std::int32_t>(
                        rows[HAIR_SIM_METRIC_COLLIDER_DISTANCE] - HAIR_SIM_METRIC_DISTANCE_BIAS)) * HAIR_SIM_METRIC_DISTANCE_UNIT;
                }
                metrics.hasStrandClearance = hasColliders && rows[HAIR_SIM_METRIC_STRAND_COLLIDER_DISTANCE] != 0xFFFFFFFFu;
                if (metrics.hasStrandClearance) {
                    metrics.strandColliderDistance = static_cast<float>(static_cast<std::int32_t>(
                        rows[HAIR_SIM_METRIC_STRAND_COLLIDER_DISTANCE] - HAIR_SIM_METRIC_DISTANCE_BIAS)) * HAIR_SIM_METRIC_DISTANCE_UNIT;
                }
                metrics.strandInsideVertices = rows[HAIR_SIM_METRIC_STRAND_INSIDE_VERTICES];
                metrics.strandInsideStrands = rows[HAIR_SIM_METRIC_STRAND_INSIDE_STRANDS];
                metrics.strandInsideDepthMean = metrics.strandInsideVertices > 0u
                    ? static_cast<float>(rows[HAIR_SIM_METRIC_STRAND_INSIDE_DEPTH]) * HAIR_SIM_METRIC_DISTANCE_UNIT / static_cast<float>(metrics.strandInsideVertices) : 0.0f;
                metrics.pgiStrands = rows[HAIR_SIM_METRIC_PGI_STRANDS];
                metrics.pgiPenalties = rows[HAIR_SIM_METRIC_PGI_PENALTIES];
                {
                    // The offset is summed over the guided strands' drawn vertices: the mean is per vertex of a strand's mean.
                    const float strands = static_cast<float>((std::max)(rows[HAIR_SIM_METRIC_STRAND_ROOTS], 1u));
                    metrics.pgiOffsetMean = static_cast<float>(rows[HAIR_SIM_METRIC_PGI_OFFSET_SUM]) * HAIR_SIM_METRIC_OFFSET_UNIT /
                        static_cast<float>((std::max)(metrics.pgiStrands, 1u));
                    metrics.pgiOffsetMax = asFloat(rows[HAIR_SIM_METRIC_PGI_OFFSET_MAX]);
                    metrics.vertexMotionMean = static_cast<float>(rows[HAIR_SIM_METRIC_VERTEX_MOTION_SUM]) * HAIR_SIM_METRIC_MOTION_UNIT / strands;
                    metrics.vertexMotionMax = asFloat(rows[HAIR_SIM_METRIC_VERTEX_MOTION_MAX]);
                    metrics.lengthErrorMean = static_cast<float>(rows[HAIR_SIM_METRIC_LENGTH_ERROR_SUM]) * HAIR_SIM_METRIC_LENGTH_UNIT / strands;
                    metrics.lengthErrorMax = asFloat(rows[HAIR_SIM_METRIC_LENGTH_ERROR_MAX]);
                }
                metrics.compressionMax = asFloat(rows[HAIR_SIM_METRIC_COMPRESSION_MAX]);
                {
                    // Percentiles of |strain| from the histogram: the upper edge of the bin the share falls in.
                    std::uint64_t total = 0u;
                    for (std::uint32_t bin = 0u; bin < HAIR_SIM_METRIC_STRAIN_BINS; ++bin) total += rows[HAIR_SIM_METRIC_STRAIN_HISTOGRAM + bin];
                    metrics.strainSegments = static_cast<std::uint32_t>(total);
                    const auto percentile = [&](double share) {
                        const double wanted = share * static_cast<double>(total);
                        std::uint64_t below = 0u;
                        for (std::uint32_t bin = 0u; bin < HAIR_SIM_METRIC_STRAIN_BINS; ++bin) {
                            below += rows[HAIR_SIM_METRIC_STRAIN_HISTOGRAM + bin];
                            if (static_cast<double>(below) >= wanted) {
                                return bin + 1u < HAIR_SIM_METRIC_STRAIN_BINS
                                    ? HAIR_SIM_METRIC_STRAIN_FIRST * std::pow(2.0f, 0.5f * static_cast<float>(bin))
                                    : metrics.stretchMax;
                            }
                        }
                        return metrics.stretchMax;
                    };
                    if (total != 0u) {
                        metrics.strainP50 = (std::min)(percentile(0.50), metrics.stretchMax);
                        metrics.strainP95 = (std::min)(percentile(0.95), metrics.stretchMax);
                        metrics.strainP99 = (std::min)(percentile(0.99), metrics.stretchMax);
                    }
                }
                metrics.guideRoots = rows[HAIR_SIM_METRIC_GUIDE_ROOTS];
                metrics.guideRootError = asFloat(rows[HAIR_SIM_METRIC_GUIDE_ROOT_ERROR]);
                metrics.strandRoots = rows[HAIR_SIM_METRIC_STRAND_ROOTS];
                metrics.strandRootError = asFloat(rows[HAIR_SIM_METRIC_STRAND_ROOT_ERROR]);
                metrics.resetGuides = rows[HAIR_SIM_METRIC_RESET_GUIDES];
                metrics.resumedGuides = rows[HAIR_SIM_METRIC_RESUMED_GUIDES];
                metrics.staleGuides = rows[HAIR_SIM_METRIC_STALE_GUIDES];
                metrics.rootShift = asFloat(rows[HAIR_SIM_METRIC_ROOT_SHIFT]);
                for (std::uint32_t level = 0u; level < HAIR_MAX_GUIDE_LEVELS; ++level) {
                    metrics.levelGuides[level] = rows[HAIR_SIM_METRIC_LEVEL_GUIDES + level];
                }
                metrics.simulatedPoints = rows[HAIR_SIM_METRIC_SIMULATED_POINTS];
                metrics.evaluatedGuides = rows[HAIR_SIM_METRIC_EVALUATED_GUIDES];
                metrics.blendingGuides = rows[HAIR_SIM_METRIC_BLENDING_GUIDES];
                metrics.promotedGuides = rows[HAIR_SIM_METRIC_PROMOTED_GUIDES];
                metrics.demotedGuides = rows[HAIR_SIM_METRIC_DEMOTED_GUIDES];
                metrics.transitionMotion = asFloat(rows[HAIR_SIM_METRIC_TRANSITION_MOTION]);
                metrics.steadyMotion = asFloat(rows[HAIR_SIM_METRIC_STEADY_MOTION]);
                metrics.contactReleases = rows[HAIR_SIM_METRIC_CONTACT_RELEASES];
                metrics.contactResolves = rows[HAIR_SIM_METRIC_CONTACT_RESOLVES];
                metrics.twistIterations = rows[HAIR_SIM_METRIC_TWIST_ITERATIONS];
                metrics.twistResidual = asFloat(rows[HAIR_SIM_METRIC_TWIST_RESIDUAL]);
                metrics.substepsMax = rows[HAIR_SIM_METRIC_SUBSTEPS_MAX];
                metrics.tunnels = rows[HAIR_SIM_METRIC_TUNNELS];
                metrics.contactAdmissions = rows[HAIR_SIM_METRIC_CONTACT_ADMISSIONS];
                metrics.solvePenetration = asFloat(rows[HAIR_SIM_METRIC_SOLVE_PENETRATION]);
                metrics.substepStrainMax = asFloat(rows[HAIR_SIM_METRIC_SUBSTEP_STRAIN_MAX]);
                metrics.stretchRaised = rows[HAIR_SIM_METRIC_STRETCH_RAISED];
                metrics.stretchShortened = rows[HAIR_SIM_METRIC_STRETCH_SHORTENED];
                metrics.stretchDiscarded = rows[HAIR_SIM_METRIC_STRETCH_DISCARDED];
                metrics.frictionSlides = rows[HAIR_SIM_METRIC_FRICTION_SLIDES];
                metrics.stretchReleases = rows[HAIR_SIM_METRIC_STRETCH_RELEASES];
                metrics.frictionOvershoots = rows[HAIR_SIM_METRIC_FRICTION_OVERSHOOTS];
                metrics.nonfiniteResets = rows[HAIR_SIM_METRIC_NONFINITE_RESETS];
                metrics.gridCells = rows[HAIR_SIM_METRIC_GRID_CELLS];
                metrics.gridDenseCells = rows[HAIR_SIM_METRIC_GRID_DENSE_CELLS];
                metrics.gridMassMax = static_cast<float>(rows[HAIR_SIM_METRIC_GRID_MASS_MAX]) * known.gridKilogramsPerUnit;
                metrics.gridMass = static_cast<float>(rows[HAIR_SIM_METRIC_GRID_MASS_SUM]) * known.gridKilogramsPerUnit;
                metrics.gridRestMassMax = static_cast<float>(rows[HAIR_SIM_METRIC_GRID_REST_MASS_MAX]) * known.gridKilogramsPerUnit;
                metrics.gridPoints = rows[HAIR_SIM_METRIC_GRID_POINTS];
                const float gridPoints = static_cast<float>((std::max)(metrics.gridPoints, 1u));
                metrics.gridPicMean = static_cast<float>(rows[HAIR_SIM_METRIC_GRID_PIC_SUM]) * HAIR_SIM_METRIC_SPEED_UNIT / gridPoints;
                metrics.gridPressureMean = static_cast<float>(rows[HAIR_SIM_METRIC_GRID_PRESSURE_SUM]) * HAIR_SIM_METRIC_SPEED_UNIT / gridPoints;
                metrics.tieContainment = asFloat(rows[HAIR_SIM_METRIC_TIE_CONTAINMENT]);
                // Step S12a: measured only in a frame a tied guide took substeps; a rig asleep (nothing moved it since) keeps the share
                // last measured (it reported 0 before, and hair_ties.cs's locked ponytail failed its load check with sleep on).
                metrics.tieLoadShare = rows[HAIR_SIM_METRIC_TIE_WEIGHT] != 0u
                    ? static_cast<float>(rows[HAIR_SIM_METRIC_TIE_LOAD]) / static_cast<float>(rows[HAIR_SIM_METRIC_TIE_WEIGHT]) : known.tieLoadShare;
                metrics.tieSlide = asFloat(rows[HAIR_SIM_METRIC_TIE_SLIDE]);
                metrics.sleepingGuides = rows[HAIR_SIM_METRIC_SLEEPING_GUIDES];
                metrics.wokenGuides = rows[HAIR_SIM_METRIC_WOKEN_GUIDES];
                metrics.sleepingEvaluated = rows[HAIR_SIM_METRIC_SLEEPING_EVALUATED];
                // Stage 4 M1: shielding. An asset's instances without a grid take the mean last measured on a gridded one.
                metrics.airPoints = rows[HAIR_SIM_METRIC_AIR_POINTS];
                if (locked->instances[index].info.asset < locked->assets.size()) {
                    metrics.airFarTransmittance = locked->assets[locked->instances[index].info.asset].airTransmittance;
                }
                if (metrics.airPoints != 0u) {
                    const float airPoints = static_cast<float>(metrics.airPoints);
                    metrics.airTransmittanceMean = static_cast<float>(rows[HAIR_SIM_METRIC_AIR_TRANSMITTANCE_SUM]) * HAIR_SIM_METRIC_AIR_UNIT / airPoints;
                    metrics.airLeewardPoints = rows[HAIR_SIM_METRIC_AIR_LEEWARD_POINTS];
                    const std::uint32_t windward = metrics.airPoints - (std::min)(metrics.airLeewardPoints, metrics.airPoints);
                    const float leewardSum = static_cast<float>(rows[HAIR_SIM_METRIC_AIR_LEEWARD_SUM]) * HAIR_SIM_METRIC_AIR_UNIT;
                    metrics.airLeewardMean = metrics.airLeewardPoints != 0u ? leewardSum / static_cast<float>(metrics.airLeewardPoints) : 1.0f;
                    metrics.airWindwardMean = windward != 0u
                        ? (static_cast<float>(rows[HAIR_SIM_METRIC_AIR_TRANSMITTANCE_SUM]) * HAIR_SIM_METRIC_AIR_UNIT - leewardSum) / static_cast<float>(windward) : 1.0f;
                    metrics.airInnerPoints = rows[HAIR_SIM_METRIC_AIR_INNER_POINTS];
                    const std::uint32_t outer = metrics.airPoints - (std::min)(metrics.airInnerPoints, metrics.airPoints);
                    metrics.airInnerForceMean = metrics.airInnerPoints != 0u
                        ? static_cast<float>(rows[HAIR_SIM_METRIC_AIR_INNER_FORCE]) * HAIR_SIM_METRIC_AIR_FORCE_UNIT / static_cast<float>(metrics.airInnerPoints) : 0.0f;
                    metrics.airLost = static_cast<float>(rows[HAIR_SIM_METRIC_AIR_LOST]) * HAIR_SIM_METRIC_AIR_NEWTON_UNIT;
                    metrics.airTaken = static_cast<float>(rows[HAIR_SIM_METRIC_AIR_TAKEN]) * HAIR_SIM_METRIC_AIR_NEWTON_UNIT;
                    metrics.airOuterForceMean = outer != 0u
                        ? static_cast<float>(rows[HAIR_SIM_METRIC_AIR_OUTER_FORCE]) * HAIR_SIM_METRIC_AIR_FORCE_UNIT / static_cast<float>(outer) : 0.0f;
                    const std::uint32_t assetIndex = locked->instances[index].info.asset;
                    metrics.airTransmittanceRms = std::sqrt(static_cast<float>(rows[HAIR_SIM_METRIC_AIR_SQUARES_SUM]) * HAIR_SIM_METRIC_AIR_UNIT / airPoints);
                    if (assetIndex < locked->assets.size()) locked->assets[assetIndex].airTransmittance = metrics.airTransmittanceRms;
                }
                // Stage 4 M2: the local air field.
                metrics.airFieldSteps = rows[HAIR_SIM_METRIC_AIR_FIELD_STEPS];
                metrics.airFieldCells = rows[HAIR_SIM_METRIC_AIR_FIELD_CELLS];
                metrics.airFieldSolid = rows[HAIR_SIM_METRIC_AIR_FIELD_SOLID];
                if (metrics.airFieldCells != 0u) {
                    const float cells = static_cast<float>(metrics.airFieldCells);
                    metrics.airDivergenceRms = std::sqrt(static_cast<float>(rows[HAIR_SIM_METRIC_AIR_DIVERGENCE_SQUARES]) / cells) * HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT;
                    metrics.airDivergenceBeforeRms =
                        std::sqrt(static_cast<float>(rows[HAIR_SIM_METRIC_AIR_DIVERGENCE_BEFORE_SQUARES]) / cells) * HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT;
                    metrics.airDivergenceFinalRms =
                        std::sqrt(static_cast<float>(rows[HAIR_SIM_METRIC_AIR_DIVERGENCE_FINAL_SQUARES]) / cells) * HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT;
                    metrics.airDivergenceMax = static_cast<float>(rows[HAIR_SIM_METRIC_AIR_DIVERGENCE_MAX]) * 0.1f * HAIR_SIM_METRIC_AIR_DIVERGENCE_UNIT;
                    metrics.airEnergy = static_cast<float>(rows[HAIR_SIM_METRIC_AIR_ENERGY]) * HAIR_SIM_METRIC_AIR_ENERGY_UNIT;
                    metrics.airSpeedMax = static_cast<float>(rows[HAIR_SIM_METRIC_AIR_SPEED_MAX]) * 1.0e-3f;
                    metrics.airWakeCells = rows[HAIR_SIM_METRIC_AIR_WAKE_CELLS];
                    metrics.airWakeSpeed = metrics.airWakeCells != 0u
                        ? static_cast<float>(static_cast<std::int32_t>(rows[HAIR_SIM_METRIC_AIR_WAKE_SUM])) * HAIR_SIM_METRIC_AIR_UNIT / static_cast<float>(metrics.airWakeCells)
                        : 0.0f;
                }
                metrics.airFieldPoints = rows[HAIR_SIM_METRIC_AIR_FIELD_POINTS];
                metrics.airRelativeMax = static_cast<float>(rows[HAIR_SIM_METRIC_AIR_RELATIVE_MAX]) * 1.0e-3f;
                metrics.airTakenSteps = static_cast<float>(static_cast<std::int32_t>(rows[HAIR_SIM_METRIC_AIR_TAKEN_STEPS])) * HAIR_SIM_METRIC_AIR_NEWTON_UNIT; // stage 4 M3
                metrics.guardSubsteps = rows[HAIR_SIM_METRIC_GUARD_SUBSTEPS]; // step S10a
                metrics.guardSplits = rows[HAIR_SIM_METRIC_GUARD_SPLITS];
                metrics.guardRetries = rows[HAIR_SIM_METRIC_GUARD_RETRIES];
                metrics.guardExtraPasses = rows[HAIR_SIM_METRIC_GUARD_EXTRA_PASSES];
                metrics.guardCapped = rows[HAIR_SIM_METRIC_GUARD_CAPPED];
                metrics.wavePartsMax = rows[HAIR_SIM_METRIC_WAVE_PARTS]; // step S10g
                metrics.guardFutile = rows[HAIR_SIM_METRIC_GUARD_FUTILE];
                metrics.guardSqueezed = rows[HAIR_SIM_METRIC_GUARD_SQUEEZED]; // step S11a
                metrics.coveredGuides = rows[HAIR_SIM_METRIC_COVERED_GUIDES];
                metrics.activeGuides = rows[HAIR_SIM_METRIC_ACTIVE_GUIDES]; // step S11c
                metrics.frameVelocityGuides = rows[HAIR_SIM_METRIC_FRAME_VELOCITY_GUIDES]; // step S12a
                metrics.segmentInside = rows[HAIR_SIM_METRIC_SEGMENT_INSIDE]; // step S12c
                metrics.segmentDepth = static_cast<float>(rows[HAIR_SIM_METRIC_SEGMENT_DEPTH]) * HAIR_SIM_METRIC_DISTANCE_UNIT;
                metrics.segmentContacts = rows[HAIR_SIM_METRIC_SEGMENT_CONTACTS];
                metrics.coverGuides = rows[HAIR_SIM_METRIC_COVER_GUIDES]; // step S11e
                metrics.coverPoints = rows[HAIR_SIM_METRIC_COVER_POINTS];
                metrics.coverCulled = rows[HAIR_SIM_METRIC_COVER_CULLED];
                metrics.coverClamped = rows[HAIR_SIM_METRIC_COVER_CLAMPED];
                metrics.coverPoking = rows[HAIR_SIM_METRIC_COVER_POKING];
                metrics.broadGuides = rows[HAIR_SIM_METRIC_BROAD_GUIDES]; // step S11b
                metrics.broadColliders = rows[HAIR_SIM_METRIC_BROAD_COLLIDERS];
                for (std::uint32_t bin = 0u; bin < HAIR_SIM_METRIC_SUBSTEP_BIN_COUNT; ++bin) metrics.substepBins[bin] = rows[HAIR_SIM_METRIC_SUBSTEP_BINS + bin];
                for (std::uint32_t field = 0u; field < HAIR_SIM_METRIC_WORK_FIELDS; ++field) // step S12b
                {
                    metrics.workMax[field] = rows[HAIR_SIM_METRIC_WORK_MAX + field];
                    metrics.workSum[field] = rows[HAIR_SIM_METRIC_WORK_SUM + field];
                }
                metrics.broadMisses = rows[HAIR_SIM_METRIC_BROAD_MISSES];
                metrics.hasBroadClosest = rows[HAIR_SIM_METRIC_BROAD_CLOSEST] != 0xFFFFFFFFu;
                if (metrics.hasBroadClosest) {
                    metrics.broadClosest = static_cast<float>(static_cast<std::int32_t>(
                        rows[HAIR_SIM_METRIC_BROAD_CLOSEST] - HAIR_SIM_METRIC_DISTANCE_BIAS)) * HAIR_SIM_METRIC_DISTANCE_UNIT;
                    locked->simStatus.broadClosest = (std::min)(locked->simStatus.broadClosest, metrics.broadClosest);
                }
                if (metrics.broadMisses != 0u) {
                    locked->simStatus.broadMisses += metrics.broadMisses;
                    ++locked->simStatus.broadMissFrames;
                    spdlog::error("Hair: broad phase missed {} contacts in frame {} (instance {}; closest {} m)", metrics.broadMisses, frameNumber, index,
                        metrics.broadClosest);
                }
                metrics.contacts = rows[HAIR_SIM_METRIC_CONTACTS]; // step S10b
                metrics.contactsLoaded = rows[HAIR_SIM_METRIC_CONTACTS_LOADED];
                metrics.contactsSliding = rows[HAIR_SIM_METRIC_CONTACTS_SLIDING];
                metrics.contactsCreated = rows[HAIR_SIM_METRIC_CONTACTS_CREATED];
                metrics.contactsReleased = rows[HAIR_SIM_METRIC_CONTACTS_RELEASED];
                metrics.contactListingsDropped = rows[HAIR_SIM_METRIC_CONTACT_LISTINGS_DROPPED];
                metrics.contactVisitsCut = rows[HAIR_SIM_METRIC_CONTACT_VISITS_CUT];
                metrics.contactSlotsFull = rows[HAIR_SIM_METRIC_CONTACT_SLOTS_FULL];
                metrics.contactCandidates = rows[HAIR_SIM_METRIC_CONTACT_CANDIDATES];
                metrics.contactLiftShare = rows[HAIR_SIM_METRIC_CONTACT_WEIGHT] != 0u
                    ? static_cast<float>(rows[HAIR_SIM_METRIC_CONTACT_LIFT]) / static_cast<float>(rows[HAIR_SIM_METRIC_CONTACT_WEIGHT]) : 0.0f;
                auto& kept = locked->instances[index].simMetrics;
                if (!kept.valid || metrics.frame >= kept.frame) kept = metrics;
            }
        });
}

// Reads the probe buffer back after the frame whose probe pass fills it, and writes its header and rows to the file.
void HairRuntime::State::RequestProbe(const std::shared_ptr<State>& self)
{
    const auto finish = [state = std::weak_ptr<State>(self), path = probe.path](std::string error, std::uint32_t rows) {
        if (error.empty()) {
            spdlog::info("Hair: wrote {} probe rows to '{}'", rows, path);
        } else {
            spdlog::error("Hair: probe: {}", error);
        }
        if (const auto locked = state.lock()) {
            std::scoped_lock lock(locked->mutex);
            locked->probe.state = error.empty() ? HairDebugCapture::State::Written : HairDebugCapture::State::Failed;
            locked->probe.error = std::move(error);
            locked->probe.width = rows;
        }
    };
    auto* readbacks = br::GetReadbackCaptureService();
    if (!readbacks) {
        finish("the renderer has no readback service", 0u);
        return;
    }
    readbacks->RequestReadbackCaptureAfterGraph(buffers->probe.get(), {},
        [finish, state = std::weak_ptr<State>(self), path = probe.path](br::ReadbackCaptureResult&& result) {
        if (result.data.size() < HAIR_PROBE_HEADER_WORDS * sizeof(std::uint32_t)) {
            finish("the readback is shorter than the probe header", 0u);
            return;
        }
        std::uint32_t found = 0u;
        std::memcpy(&found, result.data.data(), sizeof(found));
        const std::uint32_t rows = (std::min)(found, HAIR_PROBE_ROW_CAPACITY);
        if (const auto locked = state.lock()) {
            std::scoped_lock lock(locked->mutex);
            locked->Use(kBufferProbe, HAIR_PROBE_HEADER_WORDS + static_cast<std::uint64_t>(rows) * HAIR_PROBE_ROW_WORDS);
        }
        const std::size_t bytes = (HAIR_PROBE_HEADER_WORDS + static_cast<std::size_t>(rows) * HAIR_PROBE_ROW_WORDS) * sizeof(std::uint32_t);
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (bytes <= result.data.size()) file.write(reinterpret_cast<const char*>(result.data.data()), static_cast<std::streamsize>(bytes));
        finish(bytes <= result.data.size() && file ? std::string() : "cannot write '" + path + "'", rows);
    });
}

void HairRuntime::State::RequestSelfCheck(const std::shared_ptr<State>& self, std::uint64_t frameNumber,
    std::vector<ExpectedRoot> expected)
{
    auto* readbacks = br::GetReadbackCaptureService();
    if (!readbacks || expected.empty()) return;
    selfCheckInFlight = true;
    selfCheckFrame = frameNumber;
    readbacks->RequestReadbackCaptureAfterGraph(buffers->rootCheck.get(), {},
        [state = std::weak_ptr<State>(self), frameNumber, requestGeneration = generation,
            expected = std::move(expected)](br::ReadbackCaptureResult&& result) {
            const auto locked = state.lock();
            if (!locked) return;
            std::scoped_lock lock(locked->mutex);
            locked->selfCheckInFlight = false;
            auto& status = locked->selfCheck;
            if (!status.enabled || requestGeneration != locked->generation) return;

            status.frame = frameNumber;
            status.instances = status.skinnedInstances = status.staleInstances = status.roots = status.previousRoots = 0u;
            status.positionError = status.directionError = status.previousPositionError = status.previousDirectionError = 0.0f;
            status.motion = status.skinnedMotion = 0.0f;
            // Row i of the check buffer is root i of the list the frame's root-check pass was given. A row it did not
            // write in the checked frame says nothing; an instance with no row written was not compared.
            std::uint32_t lastInstance = HAIR_INVALID_INDEX;
            bool compared = true;
            for (const auto& root : expected) {
                const std::size_t offset = static_cast<std::size_t>(root.row) * sizeof(HairRootFramePair);
                if (offset + sizeof(HairRootFramePair) > result.data.size()) continue;
                HairRootFramePair pair;
                std::memcpy(&pair, result.data.data() + offset, sizeof(pair));
                if (root.instance != lastInstance) {
                    status.staleInstances += compared ? 0u : 1u;
                    lastInstance = root.instance;
                    compared = false;
                }
                if (root.unknown || pair.current.writtenFrame != static_cast<std::uint32_t>(frameNumber)) continue;
                if (!compared) {
                    compared = true;
                    ++status.instances;
                    status.skinnedInstances += root.skinned ? 1u : 0u;
                }
                ++status.roots;
                float& motion = root.skinned ? status.skinnedMotion : status.motion;
                motion = (std::max)(motion, Distance(pair.current.position, pair.previous.position));
                status.positionError = (std::max)(status.positionError, Distance(pair.current.position, root.current.position));
                status.directionError = (std::max)({ status.directionError, Distance(pair.current.normal, root.current.normal),
                    Distance(pair.current.tangent, root.current.tangent) });
                if (!root.hasPrevious) continue;
                ++status.previousRoots;
                status.previousPositionError =
                    (std::max)(status.previousPositionError, Distance(pair.previous.position, root.previous.position));
                status.previousDirectionError = (std::max)({ status.previousDirectionError,
                    Distance(pair.previous.normal, root.previous.normal), Distance(pair.previous.tangent, root.previous.tangent) });
            }
            status.staleInstances += compared ? 0u : 1u;
            ++status.completedChecks;
            status.totalStaleInstances += status.staleInstances;
            status.largestMotion = (std::max)(status.largestMotion, status.motion);
            status.largestSkinnedMotion = (std::max)(status.largestSkinnedMotion, status.skinnedMotion);
            status.worstPositionError = (std::max)({ status.worstPositionError, status.positionError, status.previousPositionError });
            status.worstDirectionError =
                (std::max)({ status.worstDirectionError, status.directionError, status.previousDirectionError });
            spdlog::info("Hair self-check: frame {}: {} instances ({} skinned, {} stale), {} roots ({} with a previous frame): "
                "largest position difference {:.3e} m (previous {:.3e}), largest direction difference {:.3e} (previous {:.3e}), "
                "moved {:.3e} m (skinned {:.3e})",
                frameNumber, status.instances, status.skinnedInstances, status.staleInstances, status.roots, status.previousRoots,
                status.positionError, status.previousPositionError, status.directionError, status.previousDirectionError,
                status.motion, status.skinnedMotion);
        });
}

// Step S11d: the Hair.SimPrevious row (after the instances') of an entity some collider follows this frame; a new entity takes a
// free row (one no collider followed last frame). HAIR_INVALID_INDEX when every row is taken.
std::uint32_t HairRuntime::State::ColliderEntityRow(std::uint64_t sceneID, std::uint64_t frameNumber)
{
    std::uint32_t free = HAIR_INVALID_INDEX;
    for (std::uint32_t row = 0u; row < colliderEntities.size(); ++row) {
        ColliderEntity& entity = colliderEntities[row];
        if (entity.sceneID == sceneID) {
            entity.usedFrame = frameNumber;
            return capacities.instances + row;
        }
        if (free == HAIR_INVALID_INDEX && (entity.sceneID == 0u || (entity.usedFrame != frameNumber && entity.usedFrame + 1u < frameNumber))) {
            free = row;
        }
    }
    if (free == HAIR_INVALID_INDEX) {
        if (colliderEntities.size() >= capacities.colliderEntities) return HAIR_INVALID_INDEX;
        free = static_cast<std::uint32_t>(colliderEntities.size());
        colliderEntities.emplace_back();
    }
    colliderEntities[free] = ColliderEntity{};
    colliderEntities[free].sceneID = sceneID;
    colliderEntities[free].usedFrame = frameNumber;
    return capacities.instances + free;
}

// Step S11d (docs/hair.md, "Colliders"): every frame, before the instances' rows. The scene's colliders as rows of
// Hair.SceneColliders: each instance's own (hair.colliders: on its entity and attach bone, its body or a named entity), the mesh
// fields (shared per entity and settings: one row each, whoever names it), and the scene's (hair.scene_colliders). Each instance's
// list: its own colliders, its mesh fields, then the scene's whose box swept over the frame comes within its reach (the groom's
// bounds' middle and Asset::gridRadius, which no strand leaves, at this frame's and the last frame's pose), at most
// HAIR_MAX_COLLIDERS_PER_INSTANCE (the rest dropped and counted). The entities they follow take Hair.SimPrevious rows (the model
// the frame before bound, as for the instances' own: step S10e). Then the mesh fields named by some list: their proxies placed,
// their boxes fitted, built the first time and again in each frame a skinned entity's pose changed while a user is simulated.
void HairRuntime::State::PlanColliders(const HairFrameInputs& inputs, const HairUpload& upload, HairFramePlan& plan, bool simulating)
{
    const std::uint64_t frameNumber = inputs.frameNumber;
    const HairFrameObjects& objects = inputs.objects;
    const auto read = [&](std::uint32_t row, ObjectMatrices& matrices) {
        return objects.image && objects.rowStride >= sizeof(ObjectMatrices) && row < objects.rowCount &&
            ReadImage(*objects.image, static_cast<std::size_t>(row) * objects.rowStride, &matrices, sizeof(matrices));
    };
    const auto same = [](const XMFLOAT4X4& a, const XMFLOAT4X4& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; };
    // A collider entity's row: its Hair.SimPrevious row, tracked (the model bound the frame before) the first time it is named.
    std::vector<std::uint8_t> tracked(capacities.colliderEntities, 0u);
    const auto entityRow = [&](std::uint64_t sceneID) -> std::uint32_t {
        const std::uint32_t row = ColliderEntityRow(sceneID, frameNumber);
        if (row == HAIR_INVALID_INDEX || tracked[row - capacities.instances]) return row;
        tracked[row - capacities.instances] = 1u;
        ColliderEntity& entity = colliderEntities[row - capacities.instances];
        const bool known = simulating && entity.publishedModelValid;
        entity.publishedModelValid = false;
        entity.simPreviousModel = known ? entity.publishedModel : XMFLOAT4X4{};
        const auto state = br::extensions::FindSceneEntityRenderState(sceneID);
        ObjectMatrices matrices{};
        if (simulating && state && read(state->perObjectBufferIndex, matrices)) {
            if (known && !same(matrices.previousModel, entity.publishedModel)) {
                ++simStatus.fieldPreviousMismatches; // (the publication's previous model is not the one the frame before bound)
                const float dx = matrices.previousModel._41 - entity.publishedModel._41;
                const float dy = matrices.previousModel._42 - entity.publishedModel._42;
                const float dz = matrices.previousModel._43 - entity.publishedModel._43;
                simStatus.fieldPreviousShiftMax = (std::max)(simStatus.fieldPreviousShiftMax, std::sqrt(dx * dx + dy * dy + dz * dz));
            }
            entity.publishedModel = matrices.model;
            entity.publishedModelValid = true;
        }
        return row;
    };
    // An entity's transform this frame for the CPU broad phase: its model, through a joint's skin matrix when `bone` names one.
    const auto worldOf = [&](std::uint64_t sceneID, const std::shared_ptr<Skeleton>& skeleton, std::uint32_t bone, XMMATRIX& transform) {
        const auto state = br::extensions::FindSceneEntityRenderState(sceneID);
        ObjectMatrices matrices{};
        if (!state || !read(state->perObjectBufferIndex, matrices)) return false;
        transform = XMLoadFloat4x4(&matrices.model);
        if (skeleton && bone != HAIR_INVALID_INDEX) {
            const auto pose = skeleton->GetBoneMatrices();
            const auto inverseBind = skeleton->GetInverseBindMatrices();
            if (bone < pose.size() && bone < inverseBind.size()) transform = XMMatrixMultiply(XMMatrixMultiply(inverseBind[bone], pose[bone]), transform);
        }
        return true;
    };
    const auto boxOf = [](const std::array<Float3, 8>& corners, std::size_t count, float grow, Float3& low, Float3& high) {
        low = high = corners[0];
        for (std::size_t k = 1u; k < count; ++k) {
            low = Min(low, corners[k]);
            high = Max(high, corners[k]);
        }
        low = low - Float3{ grow, grow, grow };
        high = high + Float3{ grow, grow, grow };
    };
    const auto overlap = [](Float3 lowA, Float3 highA, Float3 lowB, Float3 highB) {
        return lowA.x <= highB.x && lowB.x <= highA.x && lowA.y <= highB.y && lowB.y <= highA.y && lowA.z <= highB.z && lowB.z <= highA.z;
    };

    std::vector<HairSceneColliderGPU> definitions;
    for (auto& field : fields) {
        if (!field) continue;
        field->definition = HAIR_INVALID_INDEX;
        field->users = 0u;
        field->usedBySimulated = false;
        field->firstBuild = false;
    }
    // A field's row (made once a frame, the first time a list names it).
    const auto fieldDefinition = [&](MeshField& field) -> std::uint32_t {
        if (field.definition != HAIR_INVALID_INDEX) return field.definition;
        if (field.sceneID == 0u || !field.error.empty() || definitions.size() >= capacities.sceneColliders) return HAIR_INVALID_INDEX;
        const auto state = br::extensions::FindSceneEntityRenderState(field.sceneID);
        if (!state || state->perObjectBufferIndex >= objects.rowCount) return HAIR_INVALID_INDEX;
        const std::uint32_t previousRow = entityRow(field.sceneID);
        HairSceneColliderGPU row{};
        row.kind = HAIR_COLLIDER_KIND_FIELD;
        row.field = field.row;
        row.objectIndex = state->perObjectBufferIndex;
        row.previousRow = previousRow;
        row.skinningInstanceSlot = HAIR_INVALID_INDEX; // (a field follows its entity's model; its skin deforms the field itself)
        row.bone = HAIR_INVALID_INDEX;
        field.definition = static_cast<std::uint32_t>(definitions.size());
        definitions.push_back(row);
        return field.definition;
    };

    // The scene's colliders: their rows and their boxes swept over the frame (this frame's and the last frame's).
    struct SceneCandidate {
        std::uint32_t definition = HAIR_INVALID_INDEX;
        Float3 low{};
        Float3 high{};
        std::uint64_t sceneID = 0u;
        MeshField* field = nullptr;
        bool fresh = false;
        std::string entity; // step S11e
    };
    std::vector<SceneCandidate> candidates;
    for (auto& collider : sceneColliders) {
        XMMATRIX transform;
        if (collider.sceneID == 0u || !collider.error.empty() || !worldOf(collider.sceneID, collider.skeleton, collider.request.bone, transform)) {
            collider.lastValid = false;
            continue;
        }
        std::array<Float3, 8> corners{};
        std::size_t cornerCount = 2u;
        float grow = 0.0f;
        if (collider.request.field) {
            if (!collider.field || !collider.field->mesh) continue;
            const Float3 low = collider.field->mesh->boundsMin - Float3{ collider.field->request.marginMetres, collider.field->request.marginMetres,
                collider.field->request.marginMetres };
            const Float3 high = collider.field->mesh->boundsMax + Float3{ collider.field->request.marginMetres, collider.field->request.marginMetres,
                collider.field->request.marginMetres };
            for (std::uint32_t k = 0u; k < 8u; ++k) {
                const Float3 local{ (k & 1u) ? high.x : low.x, (k & 2u) ? high.y : low.y, (k & 4u) ? high.z : low.z };
                corners[k] = Store(XMVector3TransformCoord(Load(local), transform));
            }
            cornerCount = 8u;
        } else {
            corners[0] = Store(XMVector3TransformCoord(Load(collider.request.a), transform));
            corners[1] = Store(XMVector3TransformCoord(Load(collider.request.b), transform));
            grow = collider.request.radius * XMVectorGetX(XMVector3Length(transform.r[0]));
        }
        Float3 low;
        Float3 high;
        boxOf(corners, cornerCount, grow, low, high);
        SceneCandidate candidate;
        candidate.low = collider.lastValid ? Min(low, collider.lastLow) : low;
        candidate.high = collider.lastValid ? Max(high, collider.lastHigh) : high;
        candidate.sceneID = collider.sceneID;
        candidate.fresh = collider.fresh;
        candidate.entity = collider.request.entity;
        collider.fresh = false;
        collider.lastLow = low;
        collider.lastHigh = high;
        collider.lastValid = true;
        if (collider.request.field) {
            candidate.field = collider.field.get();
        } else {
            const auto state = br::extensions::FindSceneEntityRenderState(collider.sceneID);
            if (!state || definitions.size() >= capacities.sceneColliders) continue;
            HairSceneColliderGPU row{};
            row.a = collider.request.a;
            row.b = collider.request.b;
            row.radius = collider.request.radius;
            row.kind = HAIR_COLLIDER_KIND_CAPSULE;
            row.objectIndex = state->perObjectBufferIndex;
            row.previousRow = entityRow(collider.sceneID);
            row.skinningInstanceSlot = collider.skeleton ? state->skinningInstanceSlot : HAIR_INVALID_INDEX;
            row.bone = collider.skeleton ? collider.request.bone : HAIR_INVALID_INDEX;
            candidate.definition = static_cast<std::uint32_t>(definitions.size());
            definitions.push_back(row);
        }
        candidates.push_back(candidate);
    }

    // Each instance's list.
    std::vector<std::uint8_t> planned(instances.size(), 0u);
    for (std::uint32_t instanceIndex = 0u; instanceIndex < instances.size(); ++instanceIndex) {
        Instance& instance = instances[instanceIndex];
        instance.colliderList.clear();
        instance.colliderListEntities.clear();
        instance.colliderListFields.clear();
        instance.listFields = 0u;
        instance.collidersWake = false;
        if (instance.info.state != HairInstanceState::Attached) continue;
        const auto entity = br::extensions::FindSceneEntityRenderState(instance.stableSceneID);
        if (!entity || entity->perObjectBufferIndex >= objects.rowCount) continue;
        planned[instanceIndex] = 1u;
        const bool skinned = instance.skeleton && entity->skinningInstanceSlot != HAIR_INVALID_INDEX;
        const std::uint32_t attachBone = instance.info.mode == HairAttachMode::Bone ? instance.attachBone : HAIR_INVALID_INDEX;
        const auto add = [&](std::uint32_t definition, bool own, const std::string& name) {
            if (definition == HAIR_INVALID_INDEX) return;
            if (instance.colliderList.size() >= HAIR_MAX_COLLIDERS_PER_INSTANCE) {
                ++collidersDropped;
                return;
            }
            instance.colliderList.push_back(definition | (own ? HAIR_COLLIDER_LIST_OWN : 0u));
            instance.colliderListEntities.push_back(name); // step S11e
            instance.colliderListFields.push_back(definitions[definition].kind == HAIR_COLLIDER_KIND_FIELD ? 1u : 0u);
        };
        // Its reach this frame and the last (the groom's bounds' middle through its transform, or its attach joint's, grown by
        // Asset::gridRadius, which no strand leaves): colliders whose box swept over the frame stays outside it are left out.
        bool reached = false;
        Float3 reachLow{};
        Float3 reachHigh{};
        {
            XMMATRIX transform;
            if (worldOf(instance.stableSceneID, skinned ? instance.skeleton : nullptr, attachBone, transform)) {
                const Asset& asset = assets[instance.info.asset];
                const Float3 middle = (asset.groom.boundsMin + asset.groom.boundsMax) * 0.5f;
                const float scale = XMVectorGetX(XMVector3Length(transform.r[0]));
                // (Per-root skinning moves roots off the entity's transform: a wider reach stands for that.)
                const float reach = asset.gridRadius * scale + 2.0f * HAIR_SIM_BROAD_SLACK + (skinned && attachBone == HAIR_INVALID_INDEX ? 0.5f : 0.0f);
                const Float3 centre = Store(XMVector3TransformCoord(Load(middle), transform));
                reachLow = centre - Float3{ reach, reach, reach };
                reachHigh = centre + Float3{ reach, reach, reach };
                const Float3 lastLow = instance.reachValid ? instance.reachLow : reachLow;
                const Float3 lastHigh = instance.reachValid ? instance.reachHigh : reachHigh;
                instance.reachLow = reachLow;
                instance.reachHigh = reachHigh;
                instance.reachValid = true;
                reachLow = Min(reachLow, lastLow);
                reachHigh = Max(reachHigh, lastHigh);
                reached = asset.gridRadius > 0.0f;
            } else {
                instance.reachValid = false;
            }
        }
        // Its own colliders: on its entity (and attach bone), its body, or a named entity (and that entity's joint).
        instance.colliderSceneIDs.resize(instance.colliders.size(), 0u);
        for (std::size_t c = 0u; c < instance.colliders.size(); ++c) {
            const HairCollider& collider = instance.colliders[c];
            std::uint64_t sceneID = instance.stableSceneID;
            if (!collider.entity.empty()) sceneID = instance.colliderSceneIDs[c];
            else if (collider.body && instance.bodySceneID != 0u) sceneID = instance.bodySceneID;
            const auto state = sceneID != 0u ? br::extensions::FindSceneEntityRenderState(sceneID) : std::nullopt;
            if (!state || state->perObjectBufferIndex >= objects.rowCount || definitions.size() >= capacities.sceneColliders) continue;
            const bool own = sceneID == instance.stableSceneID;
            // Step S11d: one whose box (this frame's and the last) stays outside the reach is left out of the list (it cannot touch the
            // hair). A joint of another entity is not posed on the CPU: such a collider is always listed.
            const bool ownTransform = own && collider.entity.empty();
            if (reached && (ownTransform || collider.bone == HAIR_INVALID_INDEX)) {
                XMMATRIX transform;
                if (worldOf(sceneID, ownTransform && skinned ? instance.skeleton : nullptr, ownTransform ? attachBone : HAIR_INVALID_INDEX, transform)) {
                    std::array<Float3, 8> ends{};
                    ends[0] = Store(XMVector3TransformCoord(Load(collider.a), transform));
                    ends[1] = Store(XMVector3TransformCoord(Load(collider.b), transform));
                    Float3 low;
                    Float3 high;
                    boxOf(ends, 2u, collider.radius * XMVectorGetX(XMVector3Length(transform.r[0])), low, high);
                    instance.colliderBoxes.resize(instance.colliders.size());
                    auto& last = instance.colliderBoxes[c];
                    const Float3 sweptLow = last.valid ? Min(low, last.low) : low;
                    const Float3 sweptHigh = last.valid ? Max(high, last.high) : high;
                    last = { low, high, true };
                    if (!overlap(reachLow, reachHigh, sweptLow, sweptHigh)) continue;
                }
            }
            HairSceneColliderGPU row{};
            row.a = collider.a;
            row.b = collider.b;
            row.radius = collider.radius;
            row.kind = HAIR_COLLIDER_KIND_CAPSULE;
            row.objectIndex = state->perObjectBufferIndex;
            row.previousRow = entityRow(sceneID);
            if (own && collider.entity.empty()) {
                row.skinningInstanceSlot = skinned ? entity->skinningInstanceSlot : HAIR_INVALID_INDEX;
                row.bone = attachBone;
            } else {
                row.skinningInstanceSlot = collider.bone != HAIR_INVALID_INDEX ? state->skinningInstanceSlot : HAIR_INVALID_INDEX;
                row.bone = collider.bone;
            }
            definitions.push_back(row);
            add(static_cast<std::uint32_t>(definitions.size() - 1u), own,
                !collider.entity.empty() ? collider.entity : collider.body && instance.bodySceneID != 0u ? instance.bodyEntity : instance.info.entity);
        }
        // Its mesh fields.
        for (const auto& field : instance.meshFields) {
            const std::uint32_t definition = fieldDefinition(*field);
            if (definition == HAIR_INVALID_INDEX) continue;
            add(definition, field->sceneID == instance.stableSceneID, field->request.entity);
            ++instance.listFields;
            ++field->users;
            field->usedBySimulated = field->usedBySimulated || instance.simActive;
        }
        // The scene's colliders within its reach.
        if (instance.reachValid) {
            for (const SceneCandidate& candidate : candidates) {
                if (!overlap(reachLow, reachHigh, candidate.low, candidate.high)) continue;
                const bool own = candidate.sceneID == instance.stableSceneID;
                instance.collidersChanged = instance.collidersChanged || candidate.fresh;
                if (candidate.field) {
                    const std::uint32_t definition = fieldDefinition(*candidate.field);
                    if (definition == HAIR_INVALID_INDEX ||
                        std::ranges::find(instance.colliderList, definition | (own ? HAIR_COLLIDER_LIST_OWN : 0u)) != instance.colliderList.end()) {
                        continue;
                    }
                    add(definition, own, candidate.entity);
                    ++instance.listFields;
                    ++candidate.field->users;
                    candidate.field->usedBySimulated = candidate.field->usedBySimulated || instance.simActive;
                } else {
                    add(candidate.definition, own, candidate.entity);
                }
            }
        }
    }

    // The mesh fields: a field no instance and no scene collider names any more is freed; one that a list names is planned.
    for (auto& fieldPointer : fields) {
        if (!fieldPointer) continue;
        if (fieldPointer.use_count() == 1) {
            if (fieldPointer->cellBase != HAIR_INVALID_INDEX) meshCells.Free(fieldPointer->cellBase, fieldPointer->slotCells * fieldPointer->slots);
            spdlog::info("Hair: mesh field {} ('{}') freed", fieldPointer->row, fieldPointer->request.entity);
            fieldPointer.reset(); // (its proxy rows stay until Clear, as an asset's)
            continue;
        }
        MeshField& collider = *fieldPointer;
        if (!collider.gpuValid) {
            // (Its row may hold a field freed before: nothing until it is built.)
            const HairMeshColliderGPU empty{};
            upload(buffers->meshColliders, collider.row * sizeof(HairMeshColliderGPU), &empty, sizeof(empty));
        }
        if (collider.definition == HAIR_INVALID_INDEX || !collider.mesh) continue;
        const MeshFieldMesh& mesh = *collider.mesh;
        const auto colliderEntity = br::extensions::FindSceneEntityRenderState(collider.sceneID);
        ObjectMatrices colliderMatrices{};
        const bool colliderDrawn = colliderEntity && read(colliderEntity->perObjectBufferIndex, colliderMatrices);
        const auto vertexCount = static_cast<std::uint32_t>(mesh.positions.size());
        const std::uint32_t triangleCount = mesh.TriangleCount();
        if (colliderDrawn && collider.error.empty() && collider.vertexBase == HAIR_INVALID_INDEX) {
            if (vertexCount > capacities.meshVertices - usedMeshVertices || triangleCount > capacities.meshTriangles - usedMeshTriangles) {
                collider.error = "the mesh colliders' proxy rows are full (" + std::to_string(capacities.meshVertices) + " vertices, " +
                    std::to_string(capacities.meshTriangles) + " triangles)";
            } else {
                collider.vertexBase = usedMeshVertices;
                collider.triangleBase = usedMeshTriangles;
                usedMeshVertices += vertexCount;
                usedMeshTriangles += triangleCount;
                std::vector<HairMeshVertexGPU> vertexRows(vertexCount);
                for (std::uint32_t v = 0u; v < vertexCount; ++v) {
                    vertexRows[v].position = mesh.positions[v];
                    for (int k = 0; k < 4; ++k) {
                        vertexRows[v].joints[k] = mesh.joints.empty() ? 0u : mesh.joints[v][k];
                        vertexRows[v].weights[k] = mesh.weights.empty() ? (k == 0 ? 1.0f : 0.0f) : mesh.weights[v][k];
                    }
                }
                std::vector<HairMeshTriangleGPU> triangleRows(triangleCount);
                for (std::uint32_t t = 0u; t < triangleCount; ++t) {
                    triangleRows[t].a = mesh.indices[3u * t];
                    triangleRows[t].b = mesh.indices[3u * t + 1u];
                    triangleRows[t].c = mesh.indices[3u * t + 2u];
                }
                UploadRows(upload, buffers->meshVertices, collider.vertexBase, vertexRows.data(), vertexCount, sizeof(HairMeshVertexGPU));
                UploadRows(upload, buffers->meshTriangles, collider.triangleBase, triangleRows.data(), triangleCount, sizeof(HairMeshTriangleGPU));
            }
        }
        // The box: the proxy's bounds, clipped to the grooms' reach when every instance that owns the field (hair.mesh_collider) is on
        // its entity and no scene collider names it (the field then shares their grooms' space), grown by the margin, at the
        // entity's scale now; coarsened to fit the scratch. Made again when those bounds change (an owner added or removed).
        Float3 low = mesh.boundsMin;
        Float3 high = mesh.boundsMax;
        {
            bool clip = true;
            bool any = false;
            Float3 reachLow{ 1.0e30f, 1.0e30f, 1.0e30f };
            Float3 reachHigh{ -1.0e30f, -1.0e30f, -1.0e30f };
            for (const auto& collider2 : sceneColliders) clip = clip && collider2.field.get() != &collider;
            for (const auto& instance : instances) {
                if (std::ranges::find_if(instance.meshFields, [&](const auto& f) { return f.get() == &collider; }) == instance.meshFields.end()) continue;
                const Asset& asset = assets[instance.info.asset];
                if (instance.stableSceneID != collider.sceneID || !(asset.gridRadius > 0.0f)) {
                    clip = false;
                    break;
                }
                const Float3 middle = (asset.groom.boundsMin + asset.groom.boundsMax) * 0.5f;
                const Float3 reach{ asset.gridRadius, asset.gridRadius, asset.gridRadius };
                reachLow = Min(reachLow, middle - reach);
                reachHigh = Max(reachHigh, middle + reach);
                any = true;
            }
            if (clip && any) {
                low = Max(low, reachLow);
                high = Min(high, reachHigh);
            }
        }
        const bool boxChanged = collider.cellBase != HAIR_INVALID_INDEX &&
            (std::memcmp(&low, &collider.boxLow, sizeof(low)) != 0 || std::memcmp(&high, &collider.boxHigh, sizeof(high)) != 0);
        if (boxChanged) {
            meshCells.Free(collider.cellBase, collider.slotCells * collider.slots);
            collider.cellBase = HAIR_INVALID_INDEX;
            collider.builds = 0u;
            collider.gpuValid = false;
        }
        if (colliderDrawn && collider.error.empty() && collider.vertexBase != HAIR_INVALID_INDEX && collider.cellBase == HAIR_INVALID_INDEX) {
            const float colliderScale = (std::max)(XMVectorGetX(XMVector3Length(XMLoadFloat4x4(&colliderMatrices.model).r[0])), 1.0e-6f);
            std::uint32_t most = collider.request.maxResolution;
            MeshFieldBox box;
            for (;;) {
                box = FitMeshFieldBox(low, high, collider.request.voxelMetres / colliderScale, collider.request.marginMetres / colliderScale, most);
                if (box.CellCount() <= capacities.meshScratchCells || most <= 8u) break;
                most = most * 7u / 8u;
            }
            collider.slots = collider.skeleton ? 2u : 1u;
            const auto base = box.CellCount() <= capacities.meshScratchCells ? meshCells.Allocate(box.CellCount() * collider.slots)
                : std::optional<std::uint32_t>();
            if (!base) {
                collider.error = "no room for its field (" + std::to_string(box.CellCount() * collider.slots) + " cells; " +
                    std::to_string(meshCells.LargestFree()) + " free in one piece)";
            } else {
                collider.cellBase = *base;
                collider.slotCells = box.CellCount();
                collider.box = box;
                collider.boxLow = low;
                collider.boxHigh = high;
                collider.voxelMetres = box.voxel * colliderScale;
                spdlog::info("Hair: mesh field {} ('{}'): {} x {} x {} cells of {:.2f} mm, {} users", collider.row, collider.request.entity,
                    box.resolution[0], box.resolution[1], box.resolution[2], collider.voxelMetres * 1000.0f, collider.users);
            }
        }
        if (!collider.error.empty()) {
            if (!collider.gpuValid || collider.gpu.flags != 0u) {
                spdlog::error("Hair: mesh field {} ('{}'): {}", collider.row, collider.request.entity, collider.error);
                HairMeshColliderGPU row{};
                upload(buffers->meshColliders, collider.row * sizeof(HairMeshColliderGPU), &row, sizeof(row));
            }
            collider.gpuValid = true;
            collider.gpu.flags = 0u;
        } else if (colliderDrawn && collider.cellBase != HAIR_INVALID_INDEX) {
            // The skin matrices (inverse bind * pose) it would be built with now; a skinned field builds again when they changed,
            // while an instance that lists it is simulated.
            const bool skinnedField = collider.skeleton && colliderEntity->skinningInstanceSlot != HAIR_INVALID_INDEX;
            std::vector<XMFLOAT4X4> palette;
            if (skinnedField) {
                const auto pose = collider.skeleton->GetBoneMatrices();
                const auto inverseBind = collider.skeleton->GetInverseBindMatrices();
                const std::size_t bones = (std::min)(pose.size(), inverseBind.size());
                palette.resize(bones);
                for (std::size_t bone = 0u; bone < bones; ++bone) XMStoreFloat4x4(&palette[bone], XMMatrixMultiply(inverseBind[bone], pose[bone]));
            }
            const bool changed = palette.size() != collider.palette.size() ||
                (!palette.empty() && std::memcmp(palette.data(), collider.palette.data(), palette.size() * sizeof(XMFLOAT4X4)) != 0);
            const bool build = collider.builds == 0u || (collider.usedBySimulated && (collider.request.alwaysBuild || (skinnedField && changed)));
            HairMeshColliderGPU row{};
            row.origin = collider.box.origin;
            row.voxel = collider.box.voxel;
            row.resolutionX = collider.box.resolution[0];
            row.resolutionY = collider.box.resolution[1];
            row.resolutionZ = collider.box.resolution[2];
            row.vertexBase = collider.vertexBase;
            row.vertexCount = vertexCount;
            row.triangleBase = collider.triangleBase;
            row.triangleCount = triangleCount;
            row.objectIndex = colliderEntity->perObjectBufferIndex;
            row.previousRow = definitions[collider.definition].previousRow;
            row.skinningInstanceSlot = skinnedField ? colliderEntity->skinningInstanceSlot : HAIR_INVALID_INDEX;
            row.flags = HAIR_MESH_COLLIDER_FLAG_READY | (collider.request.solve ? 0u : HAIR_MESH_COLLIDER_FLAG_MEASURE_ONLY);
            // Step S10c: the closing radius in mesh units (below 0: one voxel).
            row.closeRadius = collider.request.closeMetres < 0.0f ? collider.box.voxel
                : collider.request.closeMetres * collider.box.voxel / (std::max)(collider.voxelMetres, 1.0e-9f);
            const auto skinnedBase = [&](std::uint32_t slot) { return slot * capacities.meshVertices + collider.vertexBase; };
            if (build) {
                // A skinned field alternates its two slots, so the frame before's field stays for the substeps' blend.
                const std::uint32_t previousSlot = collider.slot;
                const bool continuous = collider.builds != 0u && collider.builtFrame + 1u == frameNumber && collider.slots == 2u;
                collider.slot = collider.slots == 2u && collider.builds != 0u ? 1u - collider.slot : 0u;
                row.fieldBase = collider.cellBase + collider.slot * collider.slotCells;
                row.skinnedBase = skinnedBase(collider.slot);
                row.previousFieldBase = continuous ? collider.cellBase + previousSlot * collider.slotCells : row.fieldBase;
                row.previousSkinnedBase = continuous ? skinnedBase(previousSlot) : row.skinnedBase;
                // How far a proxy vertex moved in mesh space since that build (for the substeps' count).
                if (continuous && !palette.empty()) {
                    float travel = 0.0f;
                    for (std::uint32_t v = 0u; v < vertexCount; ++v) {
                        XMVECTOR now = XMVectorZero();
                        XMVECTOR before = XMVectorZero();
                        const XMVECTOR rest = XMVectorSet(mesh.positions[v].x, mesh.positions[v].y, mesh.positions[v].z, 1.0f);
                        for (int k = 0; k < 4; ++k) {
                            const std::uint32_t joint = mesh.joints.empty() ? 0u : mesh.joints[v][k];
                            const float w = mesh.weights.empty() ? (k == 0 ? 1.0f : 0.0f) : mesh.weights[v][k];
                            if (!(w > 0.0f) || joint >= palette.size() || joint >= collider.palette.size()) continue;
                            now = XMVectorAdd(now, XMVectorScale(XMVector4Transform(rest, XMLoadFloat4x4(&palette[joint])), w));
                            before = XMVectorAdd(before, XMVectorScale(XMVector4Transform(rest, XMLoadFloat4x4(&collider.palette[joint])), w));
                        }
                        travel = (std::max)(travel, XMVectorGetX(XMVector3Length(XMVectorSubtract(now, before))));
                    }
                    row.travel = travel;
                }
                if (collider.builds % 600u == 0u) {
                    spdlog::info("Hair: mesh field {}'s build {} (frame {}, skinned {}, {} bones, travel {:.4f})", collider.row,
                        collider.builds + 1u, frameNumber, skinnedField, palette.size(), row.travel);
                }
                collider.palette = std::move(palette);
                collider.builtFrame = frameNumber;
                collider.firstBuild = collider.builds == 0u; // step S10f: a new field wakes its users' guides asleep
                ++collider.builds;
                plan.meshFields.push_back({ collider.row, vertexCount, triangleCount, collider.slotCells, collider.box.resolution[0] * collider.box.resolution[1],
                    HairMeshFirstJump((std::max)({ collider.box.resolution[0], collider.box.resolution[1], collider.box.resolution[2] })), row.closeRadius > 0.0f });
            } else {
                row.fieldBase = row.previousFieldBase = collider.cellBase + collider.slot * collider.slotCells;
                row.skinnedBase = row.previousSkinnedBase = skinnedBase(collider.slot);
            }
            if (!collider.gpuValid || std::memcmp(&row, &collider.gpu, sizeof(row)) != 0) {
                upload(buffers->meshColliders, collider.row * sizeof(HairMeshColliderGPU), &row, sizeof(row));
                collider.gpu = row;
                collider.gpuValid = true;
            }
        }
    }

    // What wakes an instance's guides asleep: its colliders changed, or a field of its list built the first time.
    for (std::uint32_t index = 0u; index < instances.size(); ++index) {
        Instance& instance = instances[index];
        bool wake = instance.collidersChanged;
        for (const std::uint32_t entry : instance.colliderList) {
            const HairSceneColliderGPU& row = definitions[entry & HAIR_COLLIDER_LIST_ROW];
            if (row.kind == HAIR_COLLIDER_KIND_FIELD && row.field < fields.size() && fields[row.field] && fields[row.field]->firstBuild) wake = true;
        }
        instance.collidersWake = wake;
        if (planned[index]) instance.collidersChanged = false;
        if (!instance.colliderListUploaded || instance.colliderList != instance.uploadedColliderList) {
            std::array<std::uint32_t, HAIR_MAX_COLLIDERS_PER_INSTANCE> entries{};
            std::ranges::copy(instance.colliderList, entries.begin());
            upload(buffers->colliderLists, static_cast<std::size_t>(index) * HAIR_MAX_COLLIDERS_PER_INSTANCE * sizeof(std::uint32_t), entries.data(),
                sizeof(entries));
            instance.uploadedColliderList = instance.colliderList;
            instance.colliderListUploaded = true;
        }
    }
    if (definitions.size() != uploadedDefinitions.size() ||
        (!definitions.empty() && std::memcmp(definitions.data(), uploadedDefinitions.data(), definitions.size() * sizeof(HairSceneColliderGPU)) != 0)) {
        if (!definitions.empty()) UploadRows(upload, buffers->sceneColliders, 0u, definitions.data(), definitions.size(), sizeof(HairSceneColliderGPU));
        uploadedDefinitions = definitions;
    }
    colliderRows = static_cast<std::uint32_t>(definitions.size());
    plan.colliderRows = colliderRows;
}

// Render thread, from the root-binding pass's Update: after the frame's scene synchronization and animation upload.
void HairRuntime::UpdateFrame(const HairFrameInputs& inputs, const HairUpload& upload)
{
    const std::uint64_t frameNumber = inputs.frameNumber;
    const HairFrameObjects& objects = inputs.objects;
    auto& state = *m_state;
    std::scoped_lock lock(state.mutex);
    if (state.lastFrame == frameNumber) return;
    state.lastFrame = frameNumber;
    if (!state.buffers) {
        if (state.assets.empty()) return; // no GPU memory until a groom is loaded
        state.CreateBuffers();
    }
    const bool layered = state.render.path == HairRenderPath::Layered;
    state.EnsureVisibilityTarget(inputs.renderWidth, inputs.renderHeight, layered);
    // The upscaler takes the composite's reactive mask while the layered path is on and asks for it.
    const auto reactiveMask = layered && state.render.reactiveMask ? state.buffers->reactiveMask : nullptr;
    if (reactiveMask != state.registeredReactiveMask) {
        br::render::SetUpscalerReactiveMask(reactiveMask);
        state.registeredReactiveMask = reactiveMask;
    }
    for (auto& asset : state.assets) {
        if (!asset.uploaded) state.UploadAsset(asset, upload);
        if (!asset.guideMetricUploaded) {
            // The guide view's file metric (step S4f): zeros until one is loaded.
            std::vector<float> values = asset.guideMetric;
            values.resize(asset.groom.GuideCount(), 0.0f);
            if (!values.empty()) UploadRows(upload, state.buffers->guideMetric, asset.guideBase, values.data(), values.size(), sizeof(float));
            asset.guideMetricUploaded = true;
        }
    }

    const bool checking = state.selfCheck.enabled && !state.selfCheckInFlight &&
        (state.selfCheckFrame == kNoFrame || frameNumber >= state.selfCheckFrame + kSelfCheckFrameInterval);
    std::vector<ExpectedRoot> expected;
    std::vector<HairRootCheckSample> checkList; // the roots the root-check pass writes this frame: `expected` rows name them

    // The simulation's steps for this frame, the same for every instance.
    const bool simulating = state.sim.enabled;
    const std::uint32_t simSteps = simulating
        ? state.PlanSimSteps(state.TrackPublication(inputs, state.sim.frameSeconds > 0.0f ? state.sim.frameSeconds : inputs.deltaSeconds))
        : 0u;
    const double simTimeBefore = state.simStatus.simulatedSeconds;
    if (!simulating) {
        // (A model tracked before the simulation stopped is not the frame before's when it starts again.)
        for (auto& instance : state.instances) instance.publishedModelValid = false;
        for (auto& entity : state.colliderEntities) entity.publishedModelValid = false; // step S11d
    }
    if (simulating) {
        state.simStatus.steps += simSteps;
        state.simStatus.simulatedSeconds += static_cast<double>(simSteps) * state.sim.stepSeconds;
        state.simStatus.lastFrameSteps = simSteps;
        state.PlanSimLevels(inputs, static_cast<float>(simSteps) * state.sim.stepSeconds);
    } else {
        // Nothing is simulated: no instance holds guide rows.
        for (auto& instance : state.instances) {
            instance.simActive = instance.simUnseen = instance.simStarved = instance.simUnsettled = instance.simEvicted = false;
            state.ReleaseGuideRows(instance);
        }
    }

    HairFramePlan plan;
    // Step S11d: the scene's colliders, the instances' lists of them and the mesh fields' builds, before the instances' rows.
    state.PlanColliders(inputs, upload, plan, simulating);
    std::uint64_t planClusters = 0u;
    std::uint64_t planPoints = 0u;
    std::uint32_t gridCellsUsed = 0u;  // step S5: the frame's grid cells lent out so far
    state.gridPendingSeconds = (std::min)(state.gridPendingSeconds + static_cast<double>(simSteps) * state.sim.stepSeconds, 0.1);
    const double gridSeconds = state.gridPendingSeconds; // simulated since the grid last acted
    std::uint32_t gridStarved = 0u;
    std::uint32_t contactRowsUsed = 0u, contactInstances = 0u, contactStarved = 0u; // step S10b
    bool rigged = false; // step S12d: an instance with a rig (S7) is simulated: the team kernel does not cover ties
    std::vector<std::pair<std::uint32_t, std::uint32_t>> gridded; // instance, cells
    std::vector<std::pair<std::uint32_t, std::uint32_t>> airFielded; // stage 4 M2: instance, cells of the instances with a local air field
    std::uint32_t airCellsUsed = 0u;
    // Step S9: the frame's scratch rows lent so far, the instances the scratch did not go round for, and the far tier's.
    std::uint32_t scratchRowsUsed = 0u;
    std::uint32_t scratchStarved = 0u;
    std::uint32_t fastScratchRowsUsed = 0u, fastScratchStarved = 0u; // step S17d2: the fast solver's rows, from the top
    std::vector<std::uint32_t> fastInstances;
    state.simStatus.tierInstances = {};
    std::uint32_t clusterStampBase = 0u; // instances keep their rows of the cluster stamps: they are only ever added
    for (std::uint32_t index = 0u; index < state.instances.size(); ++index) {
        auto& instance = state.instances[index];
        instance.info.active = false;
        const std::uint32_t instanceStampBase = clusterStampBase;
        clusterStampBase += static_cast<std::uint32_t>(state.assets[instance.info.asset].groom.clusters.size());
        if (instance.info.state != HairInstanceState::Attached) continue;
        const auto entity = br::extensions::FindSceneEntityRenderState(instance.stableSceneID);
        // Not drawn (yet, or any more), or this frame's per-object buffer does not have the entity's row yet.
        if (!entity || entity->perObjectBufferIndex >= objects.rowCount) continue;
        const Asset& asset = state.assets[instance.info.asset];
        const BuiltGroom& groom = asset.groom;
        const bool skinned = instance.skeleton && entity->skinningInstanceSlot != HAIR_INVALID_INDEX;

        HairInstanceGPU gpu{};
        gpu.clusterBase = asset.clusterBase;
        gpu.clusterCount = static_cast<std::uint32_t>(groom.clusters.size());
        gpu.strandBase = asset.strandBase;
        gpu.strandCount = static_cast<std::uint32_t>(groom.strands.size());
        gpu.guideBase = asset.guideBase;
        gpu.guideCount = groom.GuideCount();
        gpu.pointBase = asset.pointBase;
        gpu.pointCount = static_cast<std::uint32_t>(groom.points.size());
        gpu.guideRestBase = asset.guideRestBase;
        gpu.tieBase = asset.tieBase;
        gpu.tieReleased = instance.tieReleased;
        gpu.perObjectIndex = entity->perObjectBufferIndex;
        gpu.clusterSeenBase = clusterStampBase <= state.capacities.clusterStamps ? instanceStampBase : HAIR_INVALID_INDEX;
        gpu.skinningInstanceSlot = skinned ? entity->skinningInstanceSlot : HAIR_INVALID_INDEX;
        gpu.attachBone = instance.info.mode == HairAttachMode::Bone ? instance.attachBone : HAIR_INVALID_INDEX;
        const HairMaterial& material = instance.info.material;
        gpu.baseColor = material.baseColor;
        gpu.roughness = material.roughness;
        gpu.sigmaA = Max(material.sigmaA, Float3{});
        gpu.betaM = std::clamp(material.betaM, 0.0f, 1.0f);
        gpu.betaN = std::clamp(material.betaN, 0.0f, 1.0f);
        gpu.alpha = std::clamp(material.alphaDegrees, -10.0f, 10.0f) * (HAIR_BSDF_PI / 180.0f);
        gpu.eta = std::clamp(material.eta, 1.01f, 3.0f);
        const RodCompliances rod = RodCompliancesOf(instance.info.physical);
        gpu.rodBendCompliance = state.sim.rodBendCompliance > 0.0f ? state.sim.rodBendCompliance : rod.bendCompliance;
        gpu.rodTwistRatio = rod.twistRatio;
        gpu.staticFriction = instance.info.physical.staticFriction;
        gpu.kineticFriction = instance.info.physical.kineticFriction;
        gpu.drag = instance.info.physical.drag;
        const HairDragCoefficients drag = DragCoefficientsOf(instance.info.physical, state.sim.medium); // stage 4 M0
        gpu.dragBuoyancy = drag.buoyancy;
        gpu.dragViscousRate = drag.viscousRate;
        gpu.dragReynoldsPerSpeed = drag.reynoldsPerSpeed;
        gpu.dragAddedMass = drag.addedMass;
        // Step S10a: the drag's exposure (hair.medium exposure): the groom's mean with per-guide exposure, else the setting.
        gpu.dragExposure = state.sim.exposure < 0.0f ? asset.exposure.mean : state.sim.exposure;
        gpu.airFarTransmittance = std::clamp(asset.airTransmittance, 0.0f, 1.0f); // stage 4 M1
        gpu.melaninVariation = std::clamp(material.melaninVariation, 0.0f, 1.0f);
        gpu.roughnessVariation = std::clamp(material.roughnessVariation, 0.0f, 1.0f);
        gpu.guidePointBase = instance.guideRowBase;
        // Step S11d: its collider list (State::PlanColliders).
        gpu.colliderListBase = index * HAIR_MAX_COLLIDERS_PER_INSTANCE;
        gpu.colliderListCount = static_cast<std::uint32_t>(instance.colliderList.size());
        // Its two path rows (step S4d, rod_smooth_path), after the entities' and the bodies' rows.
        // Simulated only with guide rows to simulate in (PlanSimLevels saw to it).
        if (instance.simActive && instance.guideRowBase == HAIR_INVALID_INDEX) instance.simActive = false;
        if (instance.simActive) {
            // The guide state is only live while it was simulated in the frame before. After a gap the guides start
            // again: from the shape the rows still hold when there is one, and from the rigid pose otherwise.
            const bool reset = instance.simResetRequested || instance.simulatedFrame == kNoFrame ||
                instance.simulatedFrame + 1u != frameNumber;
            const bool keepShape = reset && !instance.simResetRequested && instance.simStateValid;
            if (reset && !keepShape) {
                instance.simSettledSeconds = 0.0;
                instance.gridRestFrame = frameNumber; // the grid's rest frame is the next it runs in (step S5)
            }
            instance.simStateValid = true;
            gpu.simFlags = HAIR_SIM_FLAG_ENABLED | (reset ? HAIR_SIM_FLAG_RESET : 0u) | (keepShape ? HAIR_SIM_FLAG_KEEP_SHAPE : 0u) |
                (state.sim.solver != HairSolver::Fast ? HAIR_SIM_FLAG_ROD : 0u) | (asset.ownGuides ? HAIR_SIM_FLAG_OWN_GUIDES : 0u) |
                (asset.rig ? HAIR_SIM_FLAG_RIG : 0u);
            gpu.simLevel = instance.simLevel;
            // Which guides the simulate pass looks at: the levels up to the highest the level has asked for lately.
            const double highWindow = state.sim.demoteSeconds + 4.0 * state.sim.stepSeconds;
            instance.simHighSeconds += static_cast<double>(simSteps) * state.sim.stepSeconds;
            if (reset) {
                instance.simHighLevel = instance.simHighLevelBefore = instance.simLevel;
                instance.simHighSeconds = 0.0;
            } else if (instance.simHighSeconds >= highWindow) {
                instance.simHighLevelBefore = instance.simHighLevel;
                instance.simHighLevel = instance.simLevel;
                instance.simHighSeconds = 0.0;
            } else {
                instance.simHighLevel = (std::max)(instance.simHighLevel, instance.simLevel);
            }
            instance.simResetRequested = false;
            instance.simulatedFrame = frameNumber;
            instance.simLastSimulated = state.guideClock;
        } else {
            instance.simulatedFrame = kNoFrame;
            gpu.simFlags = instance.simUnseen ? HAIR_SIM_FLAG_UNSEEN : 0u;
        }
        // Step S9: the guides the simulate pass covers (a guide of level k is simulated from sFrac k + its offset, so levels 0
        // to floor of the highest sFrac lately can hold one; in the frame an instance starts or is reset, every guide), the
        // solver that simulates them (the frame's, or the fast solver for the far tier), and the scratch rows the frame's
        // solver needs for them, lent for this frame. An instance the scratch does not go round for is simulated in the far
        // tier this frame.
        std::uint32_t coveredGuides = 0u;
        bool fastTier = false; // its guides take the fast solver's kernel this frame (HAIR_SIM_FLAG_FAST_TIER)
        // Step S17b (docs/hair.md, "Choosing a solver per groom"): an instance that asks for the fast solver takes it while the
        // frame's solver keeps frames (its guides then go with the far tier's, which carries them); steps S17c, S17g: with its rig
        // (pins, ties, bundles) and covers.
        const bool framedSolver = state.sim.solver != HairSolver::Fast;
        const bool ownFast = instance.simActive && framedSolver && instance.info.solver == HairSolver::Fast;
        gpu.simScratchBase = HAIR_INVALID_INDEX;
        gpu.simTier = instance.tier;
        gpu.pgiTierWeight = instance.simActive ? instance.pgiTierWeight : 0.0f;
        if (instance.simActive) {
            const float high = (std::max)(instance.simHighLevel, instance.simHighLevelBefore);
            const auto levels = (std::min)(groom.GuideLevelCount(), static_cast<std::uint32_t>(high) + 1u);
            coveredGuides = (gpu.simFlags & HAIR_SIM_FLAG_RESET) != 0u ? gpu.guideCount : high > 0.0f ? groom.guideLevelOffsets[levels] : 0u;
            fastTier = ownFast || (framedSolver && instance.tier == HAIR_SIM_TIER_FAR && state.sim.tierFarFast);
            const std::uint32_t rows = coveredGuides < gpu.guideCount ? asset.guidePointRanges[coveredGuides].offset : asset.guidePointCount;
            if (framedSolver && !fastTier) {
                if (rows <= state.capacities.simScratchRows - scratchRowsUsed - fastScratchRowsUsed) {
                    gpu.simScratchBase = scratchRowsUsed;
                    scratchRowsUsed += rows;
                    instance.lastScratchRows = rows;
                } else {
                    fastTier = true;
                    ++scratchStarved;
                }
            }
            if (fastTier || !framedSolver) {
                // Step S17d2: the fast solver's direct bend solve keeps its factors in four of a point's rows, lent from the top of the
                // scratch down (the rod's from the bottom up: neither takes the other's until they meet). Without them its guides take
                // S17d's sweep (HairSimStatus::fastScratchStarved).
                instance.lastScratchRows = 0u;
                if (rows <= state.capacities.simScratchRows - scratchRowsUsed - fastScratchRowsUsed) {
                    fastScratchRowsUsed += rows;
                    gpu.simScratchBase = state.capacities.simScratchRows - fastScratchRowsUsed;
                    instance.lastScratchRows = rows;
                } else {
                    ++fastScratchStarved;
                }
            }
            if (fastTier) {
                gpu.simFlags |= HAIR_SIM_FLAG_FAST_TIER;
            } else if (framedSolver && (instance.gpu.simFlags & HAIR_SIM_FLAG_FAST_TIER) != 0u) {
                gpu.simFlags |= HAIR_SIM_FLAG_TIER_ENTER; // it was in the far tier in the frame before
            }
            if (gpu.simScratchBase != instance.lastScratchBase) gpu.simFlags |= HAIR_SIM_FLAG_SCRATCH_MOVED;
            instance.lastScratchBase = gpu.simScratchBase;
            // (Step S10f: and in the frame its colliders or body entity change, or a field of its list is first built, so guides
            // asleep wake against them: a still collider put over sleeping hair moves nothing that would wake it.)
            if (!(state.sim.sleepSpeed > 0.0f) || instance.collidersWake) gpu.simFlags |= HAIR_SIM_FLAG_NO_SLEEP;
            if (instance.collidersWake) gpu.simFlags |= HAIR_SIM_FLAG_COLLIDERS_PLACED; // step S11d
            ++state.simStatus.tierInstances[(std::min)(fastTier && !ownFast ? HAIR_SIM_TIER_FAR : instance.tier, 2u)];
        } else {
            instance.lastScratchBase = HAIR_INVALID_INDEX;
        }
        instance.simFarFast = fastTier && !ownFast;
        rigged = rigged || (instance.simActive && asset.rig && !fastTier); // (step S17c: a rig on the fast solver leaves the team kernel to the others)
        instance.simSolver = fastTier || !framedSolver ? HAIR_SOLVER_FAST : static_cast<std::uint32_t>(state.sim.solver);
        // Step S11e (hair.cover): its cover this frame. The covering collider is the first entry of its list on the cover's entity (a
        // field first); until it is first listed, or while the instance is not simulated, the cover waits. A collider gone from the list
        // after that (its entity removed) starts the release, which needs none. The blend's share is a smoothstep of the simulated time
        // into the phase; a frame that resets the guides starts the equip again.
        gpu.coverSlot = HAIR_INVALID_INDEX;
        gpu.coverPinBase = HAIR_INVALID_INDEX;
        gpu.coverFlags = 0u;
        if (auto& cover = instance.cover; cover.phase != 0u) {
            cover.slot = HAIR_INVALID_INDEX;
            for (int pass = 0; pass < 2 && cover.slot == HAIR_INVALID_INDEX; ++pass) {
                for (std::uint32_t k = 0u; k < instance.colliderList.size() && cover.slot == HAIR_INVALID_INDEX; ++k) {
                    if (instance.colliderListEntities[k] == cover.request.entity && (pass == 1 || instance.colliderListFields[k] != 0u)) cover.slot = k;
                }
            }
            if (instance.simActive && cover.slot == HAIR_INVALID_INDEX && cover.found && cover.phase != HAIR_COVER_RELEASE) {
                spdlog::info("Hair: instance {}'s cover collider '{}' is gone: released", index, cover.request.entity);
                cover.phase = HAIR_COVER_RELEASE;
                cover.seconds = 0.0;
                cover.start = false;
            }
            cover.found = cover.found || cover.slot != HAIR_INVALID_INDEX;
            // (Step S17c: the fast solver's kernel takes covers as the rod's does, the far tier's and the instances that chose it.)
            if (instance.simActive && cover.found && cover.pinBase != HAIR_INVALID_INDEX && state.sim.solver != HairSolver::Cosserat) {
                if ((gpu.simFlags & HAIR_SIM_FLAG_RESET) != 0u && cover.phase != HAIR_COVER_RELEASE) {
                    cover.phase = HAIR_COVER_EQUIP; // (the rows went back to the rigid pose: captured again)
                    cover.seconds = 0.0;
                    cover.start = true;
                }
                const double blend = cover.phase == HAIR_COVER_RELEASE ? cover.request.releaseSeconds : cover.request.blendSeconds;
                const auto smooth = [&](double seconds) {
                    const double t = blend > 0.0 ? std::clamp(seconds / blend, 0.0, 1.0) : 1.0;
                    return static_cast<float>(t * t * (3.0 - 2.0 * t));
                };
                const HairCoverRequest& r = cover.request;
                gpu.coverSlot = cover.slot;
                gpu.coverPinBase = cover.pinBase;
                gpu.coverFrom = cover.phase == HAIR_COVER_HELD ? 1.0f : smooth(cover.seconds);
                cover.seconds += static_cast<double>(simSteps) * state.sim.stepSeconds;
                gpu.coverTo = cover.phase == HAIR_COVER_HELD ? 1.0f : smooth(cover.seconds);
                gpu.coverFlags = cover.phase | (cover.start ? HAIR_COVER_START : 0u) | (r.cull ? HAIR_COVER_CULL : 0u);
                gpu.coverReach = r.reach;
                gpu.coverTop = r.top;
                gpu.coverShell = (std::max)(r.shell, 0.0f);
                gpu.coverCenter = r.center;
                gpu.coverRim = r.rim;
                gpu.coverRadii = r.radii;
                gpu.coverMargin = r.margin;
                gpu.coverAxis = r.axis;
                cover.share = gpu.coverTo;
                if ((gpu.simFlags & HAIR_SIM_FLAG_RESET) == 0u) cover.start = false; // (the reset frame captures nothing)
                if (cover.phase != HAIR_COVER_HELD && cover.seconds >= blend && !cover.start) {
                    if (cover.phase == HAIR_COVER_EQUIP) {
                        cover.phase = HAIR_COVER_HELD;
                        cover.seconds = 0.0;
                    } else {
                        // The release is over: the points are on their groomed pose and free from the next frame.
                        cover.phase = 0u;
                        state.coverRows.Free(cover.pinBase, cover.pinRows);
                        cover.pinBase = HAIR_INVALID_INDEX;
                        cover.pinRows = 0u;
                    }
                }
            }
        }
        if (fastTier) fastInstances.push_back(index);
        // The collective grid (step S5): cells lent for the frame to the simulated instances in turn, a cube about the
        // groom that no strand can leave (Asset::gridRadius) at the entity's scale, of gridVoxel cells (larger where that
        // would take more than gridMaxResolution a side), one cell more a side for the origin's snap to whole voxels.
        gpu.gridCellBase = HAIR_INVALID_INDEX;
        instance.gridKilogramsPerUnit = 0.0f;
        // Stage 4 M2: the grid's cells are held from frame to frame (a block, kept while its size does not change), and an
        // instance with a local air field (the near tier's, and one fading out of it) has a larger cube (airMargin, for the air
        // about the hair) of at most airResolution cells a side, below HairCapacities::airCells.
        gpu.airFieldWeight = 0.0f;
        gpu.airFieldSeconds = 0.0f;
        gpu.airFieldFlags = 0u;
        bool hasGrid = false;
        // (Step S17f: an instance on the fast solver by its own choice reads the field too; the far tier's fallback does not.)
        const bool airWanted = instance.simActive && !instance.simFarFast && state.sim.airflow && state.sim.dragModel == HairDragModel::Physical &&
            (AirFieldWanted(state.sim, instance.tier) || instance.airFieldWeight > 0.0f);
        // Step S9: the far tier has none, and the mid tier a coarser one.
        // (Step S17b: an instance on the fast solver by its own choice keeps the grid, as every instance does under hair.sim solver fast.)
        if (instance.simActive && state.sim.grid && asset.meanGuideFibre > 0.0f && asset.gridRadius > 0.0f && !instance.simFarFast &&
            !(state.sim.tiers && instance.tier == HAIR_SIM_TIER_FAR && !airWanted)) {
            ObjectMatrices matrices{};
            float scale = 1.0f;
            if (objects.image && objects.rowStride >= sizeof(ObjectMatrices) &&
                ReadImage(*objects.image, static_cast<std::size_t>(entity->perObjectBufferIndex) * objects.rowStride, &matrices, sizeof(matrices))) {
                scale = XMVectorGetX(XMVector3Length(XMLoadFloat4x4(&matrices.model).r[0]));
            }
            const bool hero = airWanted && state.sim.airHeroCoverage > 0.0f && instance.simCoverage >= state.sim.airHeroCoverage;
            const float extent = 2.0f * asset.gridRadius * scale * (airWanted ? 1.0f + state.sim.airMargin : 1.0f);
            float voxel = (std::max)(state.sim.gridVoxel, 1.0e-3f);
            const std::uint32_t most = airWanted ? (hero ? state.sim.airHeroResolution : state.sim.airResolution)
                : std::clamp(state.sim.tiers && instance.tier == HAIR_SIM_TIER_MID
                ? (std::min)(state.sim.gridMaxResolution, state.sim.tierMidGridResolution) : state.sim.gridMaxResolution, 4u, 256u);
            std::uint32_t resolution = static_cast<std::uint32_t>(std::ceil(extent / voxel)) + 1u;
            if (resolution > most) {
                resolution = most;
                voxel = extent / static_cast<float>(most - 1u);
            }
            resolution = (std::max)(resolution, 2u);
            const std::uint32_t cells = resolution * resolution * resolution;
            if (instance.gridBlockBase != HAIR_INVALID_INDEX && (instance.gridBlockCells != cells || instance.gridBlockAir != airWanted)) {
                state.ReleaseGridBlock(instance);
            }
            if (instance.gridBlockBase == HAIR_INVALID_INDEX) {
                std::optional<std::uint32_t> block;
                if (airWanted) {
                    block = state.gridBlocksAir.Allocate(cells);
                } else if ((block = state.gridBlocksRest.Allocate(cells))) {
                    *block += state.gridBlocksAir.capacity;
                } else {
                    block = state.gridBlocksAir.Allocate(cells);
                }
                if (block) {
                    instance.gridBlockBase = *block;
                    instance.gridBlockCells = cells;
                    instance.gridBlockAir = airWanted;
                    instance.airFieldReset = true; // new cells hold no field
                }
            }
            if (instance.gridBlockBase != HAIR_INVALID_INDEX) {
                hasGrid = true;
                gpu.gridCellBase = instance.gridBlockBase;
                gpu.gridResolution = resolution;
                gpu.gridCentre = (groom.boundsMin + groom.boundsMax) * 0.5f;
                gpu.gridVoxel = voxel;
                gpu.gridMassScale = HAIR_GRID_POINT_UNITS / asset.meanGuideFibre;
                // The first frame the grid runs in after a reset measures the rest frame (HAIR_SIM_FLAG_GRID_REST).
                if (instance.gridRestFrame != kNoFrame && frameNumber > instance.gridRestFrame && simSteps != 0u) {
                    gpu.simFlags |= HAIR_SIM_FLAG_GRID_REST;
                    instance.gridRestFrame = kNoFrame;
                }
                gridCellsUsed += cells;
                gridded.emplace_back(index, cells);
                const GroomPhysicalMaterial& physical = instance.info.physical;
                instance.gridKilogramsPerUnit = asset.meanGuideFibre * scale * physical.fibreDensity * 3.14159265f *
                    physical.fibreRadius * physical.fibreRadius / HAIR_GRID_POINT_UNITS;
                // Stage 4 M2: the local air field, stepped every airInterval grid frames (a hero's every one) over the seconds
                // since it last stepped; one that starts again steps at once, and its guides read it from that step on.
                if (airWanted && instance.gridBlockAir) {
                    instance.airPendingSeconds += static_cast<double>(simSteps) * state.sim.stepSeconds;
                    if (simSteps != 0u) ++instance.airFrames;
                    const std::uint32_t interval = hero ? 1u : state.sim.airInterval;
                    const bool step = simSteps != 0u && (instance.airFieldReset || instance.airFrames >= interval);
                    gpu.airFieldFlags = HAIR_AIR_FIELD_LIVE | (step && instance.airFieldReset ? HAIR_AIR_FIELD_RESET : 0u);
                    if (step) {
                        gpu.airFieldSeconds = static_cast<float>((std::min)(instance.airPendingSeconds, 0.1));
                        instance.airPendingSeconds = 0.0;
                        instance.airFrames = 0u;
                        instance.airFieldReset = false;
                    }
                    gpu.airFieldWeight = instance.airFieldReset ? 0.0f : std::clamp(instance.airFieldWeight, 0.0f, 1.0f);
                    airFielded.emplace_back(index, cells);
                    airCellsUsed += cells;
                }
            } else {
                ++gridStarved;
            }
        }
        if (!hasGrid) {
            state.ReleaseGridBlock(instance);
            instance.airFieldReset = true;
        }
        // Step S10b, guide contacts (hair.sim guide_contacts): a near-tier instance of the rod solver holds contact rows from
        // frame to frame (one per guide point of its asset); new rows, or a reset, start with every slot empty. Its guides' lock
        // radii are at the entity's scale and wider by the square root of the guides each simulated guide stands for, whose
        // fibre (mass) it carries too.
        gpu.contactBase = HAIR_INVALID_INDEX;
        gpu.contactRadiusScale = 0.0f;
        gpu.contactMassScale = 0.0f;
        const bool contactsWanted = instance.simActive && state.sim.guideContacts && state.sim.solver == HairSolver::Rod && !fastTier &&
            (!state.sim.tiers || instance.tier == HAIR_SIM_TIER_NEAR) && asset.meanGuideFibre > 0.0f && asset.guideContactRadius.size() == gpu.guideCount;
        if (!contactsWanted && state.sim.guideContacts && instance.simActive && !instance.contactRefusalLogged) {
            instance.contactRefusalLogged = true;
            spdlog::info("Hair: instance {} has no guide contacts: solver rod {}, far-tier fallback {}, tier {}, fibre {}, radii {} of {} guides", instance.info.id,
                state.sim.solver == HairSolver::Rod, fastTier, instance.tier, asset.meanGuideFibre, asset.guideContactRadius.size(), gpu.guideCount);
        }
        if (!contactsWanted) {
            state.ReleaseContactBlock(instance);
        } else if (instance.contactBlockBase == HAIR_INVALID_INDEX) {
            if (const auto block = state.contactBlocks.Allocate(asset.guidePointCount)) {
                instance.contactBlockBase = *block;
                instance.contactBlockRows = asset.guidePointCount;
                gpu.simFlags |= HAIR_SIM_FLAG_CONTACT_RESET;
                std::vector<float> radii = asset.guideContactRadius;
                std::nth_element(radii.begin(), radii.begin() + radii.size() / 2, radii.end());
                spdlog::info("Hair: instance {} has guide contacts: {} rows from {}, lock radius median {} (groom units)", instance.info.id,
                    asset.guidePointCount, *block, radii.empty() ? 0.0f : radii[radii.size() / 2]);
            } else {
                ++contactStarved;
                if (!instance.contactRefusalLogged) {
                    instance.contactRefusalLogged = true;
                    spdlog::warn("Hair: instance {} has no guide contacts: its {} rows do not fit HairCapacities::contactRows", instance.info.id, asset.guidePointCount);
                }
            }
        }
        if (contactsWanted && instance.contactBlockBase != HAIR_INVALID_INDEX) {
            ObjectMatrices matrices{};
            float scale = 1.0f;
            if (objects.image && objects.rowStride >= sizeof(ObjectMatrices) &&
                ReadImage(*objects.image, static_cast<std::size_t>(entity->perObjectBufferIndex) * objects.rowStride, &matrices, sizeof(matrices))) {
                scale = XMVectorGetX(XMVector3Length(XMLoadFloat4x4(&matrices.model).r[0]));
            }
            // Level 0 is simulated above 0, a guide of level k >= 1 from sFrac k plus its offset (on average a share of the level
            // that grows from 0 to 1 between k and k + 1).
            float simulated = 0.0f;
            const std::uint32_t levelCount = groom.GuideLevelCount();
            for (std::uint32_t level = 0u; level < levelCount; ++level) {
                const float share = level == 0u ? 1.0f : std::clamp(instance.simLevel - static_cast<float>(level), 0.0f, 1.0f);
                simulated += share * static_cast<float>(groom.guideLevelOffsets[level + 1u] - groom.guideLevelOffsets[level]);
            }
            const float standsFor = static_cast<float>(gpu.guideCount) / (std::max)(simulated, 1.0f);
            gpu.contactBase = instance.contactBlockBase;
            gpu.contactRadiusScale = scale * std::sqrt(standsFor) * state.sim.contactRadius;
            if ((gpu.simFlags & HAIR_SIM_FLAG_CONTACT_RESET) != 0u) {
                spdlog::info("Hair: instance {} contacts: entity scale {}, guides simulated {} of {}, radius scale {}, mass scale {}", instance.info.id, scale, simulated,
                    gpu.guideCount, scale * std::sqrt(standsFor) * state.sim.contactRadius, standsFor / asset.meanGuideFibre);
            }
            gpu.contactMassScale = standsFor / asset.meanGuideFibre;
            gpu.simFlags |= HAIR_SIM_FLAG_CONTACTS;
            if ((gpu.simFlags & HAIR_SIM_FLAG_RESET) != 0u) gpu.simFlags |= HAIR_SIM_FLAG_CONTACT_RESET;
            contactRowsUsed += instance.contactBlockRows;
            ++contactInstances;
        }
        if ((gpu.airFieldFlags & HAIR_AIR_FIELD_LIVE) == 0u) {
            // No field this frame (none wanted, or no cells for one): its guides take M1's air.
            if (airWanted) instance.airFieldWeight = 0.0f;
            instance.airPendingSeconds = 0.0;
            instance.airFrames = 0u;
            instance.airFieldReset = true;
        }
        if (!instance.gpuValid || std::memcmp(&gpu, &instance.gpu, sizeof(gpu)) != 0) {
            upload(state.buffers->instances, index * sizeof(HairInstanceGPU), &gpu, sizeof(gpu));
            state.instanceBytesUploaded += sizeof(gpu);
            instance.gpu = gpu;
            instance.gpuValid = true;
        }
        instance.info.active = true;
        HairInstanceDispatch dispatch{ index, gpu.clusterCount, gpu.guideCount };
        dispatch.simulated = instance.simActive ? 1u : 0u;
        dispatch.guideLevelCount = groom.GuideLevelCount();
        if (instance.simActive) dispatch.simulateGuides = coveredGuides; // (above, with the scratch)
        std::ranges::copy(groom.guideLevelOffsets, dispatch.guideLevelOffsets.begin());
        plan.instances.push_back(dispatch);
        plan.simulate = plan.simulate || instance.simActive;
        plan.evaluatePgi = plan.evaluatePgi || (state.sim.pgi && gpu.pgiTierWeight > 0.0f); // step S14b (HairPgiWeight's conditions)
        planClusters += gpu.clusterCount;
        planPoints += gpu.pointCount;

        if (!state.selfCheck.enabled) continue;
        // The skin matrices this frame's dispatch reads: what SkeletonManager uploaded this frame (inverse bind * pose).
        std::vector<XMFLOAT4X4> skin;
        if (skinned) {
            const auto pose = instance.skeleton->GetBoneMatrices();
            const auto inverseBind = instance.skeleton->GetInverseBindMatrices();
            const std::size_t boneCount = (std::min)(pose.size(), inverseBind.size());
            const std::size_t first = instance.info.mode == HairAttachMode::Bone ? instance.attachBone : 0u;
            const std::size_t last = instance.info.mode == HairAttachMode::Bone ? first + 1u : boneCount;
            for (std::size_t bone = first; bone < last && bone < boneCount; ++bone) {
                XMStoreFloat4x4(&skin.emplace_back(), XMMatrixMultiply(inverseBind[bone], pose[bone]));
            }
        }
        if (checking) {
            const bool hasPrevious = !skinned || (instance.previousSkinFrame + 1u == frameNumber &&
                instance.previousSkin.size() == skin.size());
            // The matrices the dispatch reads: the entity's row of the per-object buffer this frame binds.
            ObjectMatrices matrices{};
            const bool haveMatrices = objects.image && objects.rowStride >= sizeof(ObjectMatrices) &&
                ReadImage(*objects.image, static_cast<std::size_t>(entity->perObjectBufferIndex) * objects.rowStride,
                    &matrices, sizeof(matrices));
            const XMMATRIX model = XMLoadFloat4x4(&matrices.model);
            const XMMATRIX previousModel = XMLoadFloat4x4(&matrices.previousModel);
            // Without them one root with no expectation marks the instance as not compared.
            const std::uint32_t count = haveMatrices ? (std::min)(state.selfCheck.rootsPerInstance, gpu.strandCount) : 0u;
            if (!haveMatrices || checkList.size() + count > HAIR_ROOT_CHECK_CAPACITY) {
                ExpectedRoot unknown;
                unknown.instance = index;
                unknown.unknown = true;
                expected.push_back(unknown);
            }
            for (std::uint32_t sample = 0u; sample < count && checkList.size() + count <= HAIR_ROOT_CHECK_CAPACITY + sample; ++sample) {
                const auto root = static_cast<std::uint32_t>(static_cast<std::uint64_t>(sample) * gpu.strandCount / count);
                const HairRootBinding& binding = groom.rootBindings[root];
                ExpectedRoot expectedRoot;
                expectedRoot.instance = index;
                expectedRoot.row = static_cast<std::uint32_t>(checkList.size());
                checkList.push_back({ index, root });
                expectedRoot.skinned = skinned;
                expectedRoot.hasPrevious = hasPrevious;
                const XMMATRIX currentSkin = skinned ? RootSkin(instance.info.mode, binding, skin) : XMMatrixIdentity();
                expectedRoot.current = MakeRootFrame(binding, currentSkin, model, frameNumber);
                if (hasPrevious) {
                    const XMMATRIX previousSkin =
                        skinned ? RootSkin(instance.info.mode, binding, instance.previousSkin) : XMMatrixIdentity();
                    expectedRoot.previous = MakeRootFrame(binding, previousSkin, previousModel, frameNumber);
                }
                expected.push_back(expectedRoot);
            }
        }
        instance.previousSkin = std::move(skin);
        instance.previousSkinFrame = skinned ? frameNumber : kNoFrame;
    }

    ++state.frames;

    // A frozen LOD keeps the visible-cluster list of the last selection while it was made for these same instances.
    plan.select = !plan.instances.empty() &&
        !(state.lod.freeze && state.selectionValid && state.selectedInstances == plan.instances);
    if (plan.select) state.selectedInstances = plan.instances;
    state.selectionValid = !plan.instances.empty();
    // The GPU decides how many clusters and vertices a frame draws. These are the most it can.
    plan.evaluateGroups = static_cast<std::uint32_t>((std::min<std::uint64_t>)(planClusters, state.capacities.visibleClusters));
    plan.rasterRows = static_cast<std::uint32_t>((std::min<std::uint64_t>)(planPoints, state.capacities.poolVertices));
    plan.debugView = state.debugView;
    plan.guideMetric = state.guideDebug.metric;
    plan.guideMetricScale = state.guideDebug.scale;
    plan.renderPath = state.render.path;
    plan.reactiveMask = state.registeredReactiveMask != nullptr;
    // Which rasterizer draws the layered path. Auto: the culled one while some groom in view has strands about a pixel
    // wide at its middle (the widest strand of the groom, at the distance of the middle of its bounds), with a tenth of
    // slack before it lets go.
    plan.rasterWidthPixels = 0.0f;
    for (const auto& dispatch : plan.instances) {
        const Instance& instance = state.instances[dispatch.instanceIndex];
        const Asset& asset = state.assets[instance.info.asset];
        const auto entity = br::extensions::FindSceneEntityRenderState(instance.stableSceneID);
        ObjectMatrices matrices{};
        if (!entity || !inputs.objects.image || inputs.objects.rowStride < sizeof(ObjectMatrices) ||
            !ReadImage(*inputs.objects.image, static_cast<std::size_t>(entity->perObjectBufferIndex) * inputs.objects.rowStride,
                &matrices, sizeof(matrices))) {
            continue;
        }
        const XMMATRIX model = XMLoadFloat4x4(&matrices.model);
        const float scale = XMVectorGetX(XMVector3Length(model.r[0]));
        const Float3 center = Store(XMVector3Transform(XMVectorSetW(Load((asset.groom.boundsMin + asset.groom.boundsMax) * 0.5f), 1.0f), model));
        if (!(OnScreenExtent(inputs, center, (asset.cullRadius * (1.0f + kSimViewRadiusMargin) + HAIR_CULL_WIDTH_MARGIN) * scale) > 0.0f)) continue;
        const float pixelsPerMetre = inputs.mainView.projectionScaleY * 0.5f * static_cast<float>(inputs.renderHeight) /
            (std::max)(Distance(center, inputs.cameraPosition), 1.0e-3f);
        plan.rasterWidthPixels = (std::max)(plan.rasterWidthPixels, asset.maxStrandWidth * scale * pixelsPerMetre);
    }
    const bool wasCulled = state.rasterCulledFrames != 0u;
    const bool wantsCulled = state.render.raster == HairRasterMode::Culled ||
        (state.render.raster == HairRasterMode::Auto && plan.rasterWidthPixels >= state.render.autoWidthPixels * (wasCulled ? 0.9f : 1.0f));
    plan.rasterCulled = state.render.path == HairRenderPath::Layered && wantsCulled && state.buffers->occlusion != nullptr &&
        !plan.instances.empty();
    state.rasterCulledFrames = plan.rasterCulled ? (std::min)(state.rasterCulledFrames + 1u, 1000u) : 0u;
    state.lastRasterWidthPixels = plan.rasterWidthPixels;
    plan.probe = !plan.instances.empty() && std::exchange(state.probeRequested, false);
    if (!checkList.empty()) {
        upload(state.buffers->rootCheckList, 0u, checkList.data(), checkList.size() * sizeof(HairRootCheckSample));
        plan.rootCheckCount = static_cast<std::uint32_t>(checkList.size());
        state.lastRootChecks = plan.rootCheckCount;
    }
    if (plan.simulate) {
        // The frame's simulation thread groups: the simulate pass's, then the guide-level pass's level by level.
        std::vector<HairSimGroup> groups;
        const auto append = [&groups](std::uint32_t instance, std::uint32_t first, std::uint32_t end) {
            for (; first < end; first += 64u) groups.push_back({ instance, first, (std::min)(64u, end - first), end });
        };
        plan.rod = state.sim.solver == HairSolver::Rod;
        plan.cosserat = state.sim.solver == HairSolver::Cosserat;
        // (Step S17c: the fast solver's kernel takes the rest test too; the cosserat kernel does not.)
        plan.restInline = state.sim.dispatch != HairSimDispatch::Ranks;
        // Step S12d: the team kernel (hairSimulateTeam.hlsli) covers the default rod configuration; what it leaves out takes the
        // inline kernel for the frame: traces, rigs, static friction or friction through the solve, segment contact, the physical
        // drag (air rows, drag in the solve) and guide contacts.
        plan.team = plan.rod && plan.restInline && (state.sim.dispatch == HairSimDispatch::Team || state.sim.dispatch == HairSimDispatch::Split) &&
            state.traceMode == HAIR_SIM_TRACE_MODE_OFF && !rigged &&
            !state.sim.rodStick && !state.sim.rodFrictionSolve && !state.sim.rodSegmentContact && state.sim.dragModel != HairDragModel::Physical &&
            contactInstances == 0u;
        plan.teamCooperative = state.sim.teamCooperative | ((std::min)(state.sim.teamCostly, 255u) << 8u) | ((std::min)(state.sim.teamParallel, 3u) << 16u) |
            (state.sim.teamSort ? 0x80000000u : 0u);
        plan.teamOrder = plan.team && state.sim.teamOrder == HairTeamOrder::On; // step S16c (auto: below, from the dispatch's groups)
        plan.teamCooperative |= plan.teamOrder ? 1u << 18u : 0u;
        // The frame solver's instances, then (step S9) the far tier's, which the fast solver's entry point takes.
        const auto farTier = [&](std::uint32_t index) { return std::ranges::find(fastInstances, index) != fastInstances.end(); };
        for (const auto& dispatch : plan.instances) {
            if (dispatch.simulated != 0u && !farTier(dispatch.instanceIndex)) append(dispatch.instanceIndex, 0u, dispatch.simulateGuides);
        }
        plan.simulateGroups = static_cast<std::uint32_t>(groups.size());
        // Step S16d: team_order auto (the default) sorts only a dispatch with more groups than the GPU holds at once; with fewer, every group
        // is resident from the start and the sort only lengthens the costliest group (S16c, S16d results).
        if (plan.team && state.sim.teamOrder == HairTeamOrder::Auto) {
            if (state.deviceResidentGroups == 0u) {
                state.deviceResidentGroups = DeviceTeamResidentGroups();
                spdlog::info("Hair: the team kernel's resident groups (device): {}", state.deviceResidentGroups);
            }
            state.teamResidentGroups = state.sim.teamResidentGroups != 0u ? state.sim.teamResidentGroups : state.deviceResidentGroups;
            plan.teamOrder = plan.simulateGroups > state.teamResidentGroups;
            plan.teamCooperative |= plan.teamOrder ? 1u << 18u : 0u;
        }
        state.simStatus.teamOrdered = plan.teamOrder;
        state.simStatus.simulateGroups = plan.simulateGroups;
        state.simStatus.teamResidentGroups = state.teamResidentGroups;
        for (const auto& dispatch : plan.instances) {
            if (dispatch.simulated != 0u && farTier(dispatch.instanceIndex)) append(dispatch.instanceIndex, 0u, dispatch.simulateGuides);
        }
        plan.fastGroups = static_cast<std::uint32_t>(groups.size()) - plan.simulateGroups;
        // Step S17h: the fast kernel's lanes a guide: as asked, or (auto) the lanes its rows leave idle: the most (up to 16) with which the
        // fullest fast row's guides still fit a group (a braid's 3 rods take 16, a 4,096-guide groom 1). More lanes for full rows bought
        // nothing (2 lanes on the 4,096-guide grooms: within noise; S17h results).
        plan.fastLanesLog2 = 0u;
        if (plan.fastGroups != 0u) {
            std::uint32_t fullest = 1u;
            for (std::size_t g = plan.simulateGroups; g < groups.size(); ++g) fullest = (std::max)(fullest, groups[g].count);
            const std::uint32_t asked = state.sim.fastLanes;
            while (plan.fastLanesLog2 < 4u && (asked != 0u ? (2u << plan.fastLanesLog2) <= asked : (fullest << (plan.fastLanesLog2 + 1u)) <= 64u)) {
                ++plan.fastLanesLog2;
            }
        }
        state.simStatus.fastLanes = 1u << plan.fastLanesLog2;
        // Step S15a: the split kernels take what the team kernel would, up to HairCapacities::splitGroups groups (else the team kernel);
        // they take no sorted collision work, cost bins or in-wave passes (team_sort, team_costly, team_parallel).
        plan.split = plan.team && state.sim.dispatch == HairSimDispatch::Split && plan.simulateGroups * 64u <= state.capacities.splitGuides;
        if (plan.split) {
            plan.teamCooperative = state.sim.teamCooperative | (plan.teamOrder ? 1u << 18u : 0u); // (step S16c: the guides' order too)
            // (Adaptive: one more than the most parts a guide took in the last frames read back; a frame needing more takes them in
            // the Finish kernel.)
            const std::uint32_t seen = *std::ranges::max_element(state.splitPartsHistory);
            plan.splitRounds = (std::min)(state.sim.splitAdaptive ? seen + 1u : state.sim.splitRounds, (std::min)(state.sim.splitRounds, HAIR_SPLIT_MAX_ROUNDS));
            state.simStatus.splitRounds = plan.splitRounds;
            plan.splitRows = state.capacities.splitGuides + 1u;
        }
        for (std::uint32_t level = 0u; level < HAIR_MAX_GUIDE_LEVELS; ++level) {
            plan.levelGroupFirst[level] = static_cast<std::uint32_t>(groups.size());
            for (const auto& dispatch : plan.instances) {
                if (dispatch.simulated == 0u || level >= dispatch.guideLevelCount) continue;
                append(dispatch.instanceIndex, dispatch.guideLevelOffsets[level], dispatch.guideLevelOffsets[level + 1u]);
            }
        }
        plan.levelGroupFirst[HAIR_MAX_GUIDE_LEVELS] = static_cast<std::uint32_t>(groups.size());
        // The grid pass's cell groups (step S5).
        plan.gridGroupFirst = static_cast<std::uint32_t>(groups.size());
        for (const auto& [instance, cells] : gridded) {
            for (std::uint32_t first = 0u; first < cells; first += HAIR_GRID_GROUP_CELLS) {
                groups.push_back({ instance, first, (std::min)(HAIR_GRID_GROUP_CELLS, cells - first), 0u });
            }
        }
        plan.gridGroups = static_cast<std::uint32_t>(groups.size()) - plan.gridGroupFirst;
        // Stage 4 M2: the local air fields' cell groups.
        plan.airGroupFirst = static_cast<std::uint32_t>(groups.size());
        for (const auto& [instance, cells] : airFielded) {
            for (std::uint32_t first = 0u; first < cells; first += HAIR_GRID_GROUP_CELLS) {
                groups.push_back({ instance, first, (std::min)(HAIR_GRID_GROUP_CELLS, cells - first), 0u });
            }
        }
        plan.airGroups = static_cast<std::uint32_t>(groups.size()) - plan.airGroupFirst;
        plan.airPressureIterations = state.sim.airPressureIterations;
        // Only in a frame that takes a step (one that takes none changes no velocity).
        plan.grid = plan.gridGroups != 0u && simSteps != 0u;
        // Stage 4 M1: the grids' air pass, with the physical drag and shielding.
        plan.gridAir = plan.grid && state.sim.dragModel == HairDragModel::Physical && state.sim.shielding && state.sim.shieldScale > 0.0f;
        plan.airField = plan.grid && plan.airGroups != 0u;
        // Step S10b: the contact pass, over the guide levels' rows, in a frame that takes a step.
        plan.contacts = contactInstances != 0u && simSteps != 0u && plan.levelGroupFirst[HAIR_MAX_GUIDE_LEVELS] > plan.levelGroupFirst[0];
        plan.contactBuckets = state.capacities.contactBuckets;
        plan.contactNodes = state.capacities.contactNodes;
        plan.contactCell = state.sim.contactCell;
        if (groups.size() > state.capacities.simGroups) {
            spdlog::error("Hair: {} simulation thread groups do not fit the {} of HairCapacities::simGroups; not simulating this frame",
                groups.size(), state.capacities.simGroups);
            plan.simulateGroups = 0u;
            plan.fastGroups = 0u;
            plan.levelGroupFirst.fill(0u);
            plan.grid = false;
            plan.gridAir = false;
            plan.gridGroups = plan.gridGroupFirst = 0u;
            plan.airField = false;
            plan.airGroups = plan.airGroupFirst = 0u;
            plan.contacts = false;
        } else if (!groups.empty()) {
            upload(state.buffers->simGroups, 0u, groups.data(), groups.size() * sizeof(HairSimGroup));
        }
        state.lastSimGroups = plan.airGroupFirst + plan.airGroups;
    } else {
        state.lastSimGroups = 0u;
    }
    state.Use(kBufferSimGroups, state.lastSimGroups);
    state.Use(kBufferSimOrder, plan.teamOrder ? HAIR_ORDER_WORDS(state.capacities.guidePoints) : 0u);
    state.Use(kBufferSimGrid, static_cast<std::uint64_t>(gridCellsUsed) * HAIR_GRID_CHANNELS);
    state.Use(kBufferGridState, state.sim.grid ? state.instances.size() : 0u);
    state.Use(kBufferGridAir, plan.gridAir ? gridCellsUsed : 0u);
    state.Use(kBufferAirWork, 2u * static_cast<std::uint64_t>(airCellsUsed));
    state.simStatus.airFieldInstances = static_cast<std::uint32_t>(airFielded.size());
    state.simStatus.gridCells = gridCellsUsed;
    state.simStatus.gridStarved = gridStarved;
    state.simStatus.contactInstances = contactInstances; // step S10b
    state.simStatus.contactRows = contactRowsUsed;
    state.simStatus.contactStarved = contactStarved;
    state.Use(kBufferContacts, static_cast<std::uint64_t>(contactRowsUsed) * HAIR_CONTACT_SLOTS * 2u);
    state.Use(kBufferContactLoad, static_cast<std::uint64_t>(contactRowsUsed) * 2u);
    state.Use(kBufferContactHeads, plan.contacts ? state.capacities.contactBuckets + 1u : 0u);
    state.Use(kBufferContactNodes, plan.contacts ? state.capacities.contactNodes : 0u);
    state.Use(kBufferSimScratch, static_cast<std::uint64_t>(scratchRowsUsed + fastScratchRowsUsed) * kSimScratchStride);
    state.simStatus.scratchRows = scratchRowsUsed;
    state.simStatus.scratchStarved = scratchStarved;
    state.simStatus.fastScratchRows = fastScratchRowsUsed;
    state.simStatus.fastScratchStarved = fastScratchStarved;
    state.PlanVolumes(inputs, upload, plan);
    state.PlanShadows(inputs, plan, planClusters, planPoints);
    // The evaluate pass's dispatch, as it records it: one over the most clusters the frame can show.
    state.evaluateDispatches += plan.evaluateGroups != 0u ? 1u : 0u;
    state.plan = plan;

    HairSimFrameGPU simFrame{};
    simFrame.stepCount = simSteps;
    simFrame.substeps = state.sim.substeps;
    simFrame.stepSeconds = state.sim.stepSeconds;
    simFrame.time = static_cast<float>(simTimeBefore);
    simFrame.gravity = state.sim.gravity;
    simFrame.fastRestRows = state.capacities.guideRest;
    simFrame.wind = state.sim.wind;
    simFrame.gustAmplitude = state.sim.gustAmplitude;
    simFrame.gustFrequency = state.sim.gustFrequency;
    simFrame.stretchCompliance = state.sim.stretchCompliance;
    simFrame.bendCompliance = state.sim.bendCompliance;
    simFrame.shapeCompliance = state.sim.solver == HairSolver::Rod ? state.sim.rodShapeCompliance
        : (state.sim.solver == HairSolver::Cosserat ? state.sim.cosseratShapeCompliance : state.sim.shapeCompliance);
    simFrame.cosseratIterations = state.sim.cosseratIterations;
    simFrame.cosseratStretchRatio = state.sim.cosseratStretchRatio;
    simFrame.cosseratStretchPasses = state.sim.cosseratStretchPasses;
    simFrame.cosseratFlags = (state.sim.cosseratSagFree ? HAIR_COSSERAT_FLAG_SAG_FREE : 0u) | (state.sim.cosseratFused ? HAIR_COSSERAT_FLAG_FUSED : 0u);
    simFrame.rodBendCompliance = state.sim.rodBendCompliance;
    simFrame.solver = static_cast<std::uint32_t>(state.sim.solver);
    simFrame.inertiaScale = state.sim.inertiaScale;
    simFrame.maxSpeed = state.sim.maxSpeed;
    simFrame.friction = state.sim.friction;
    simFrame.collisionMargin = state.sim.collisionMargin;
    simFrame.teleportDistance = state.sim.teleportDistance;
    simFrame.promoteSeconds = state.sim.promoteSeconds;
    simFrame.demoteSeconds = state.sim.demoteSeconds;
    simFrame.frameNumber = static_cast<std::uint32_t>(frameNumber);
    simFrame.traceMode = state.traceMode;
    simFrame.traceSpeed = state.traceSpeed;
    // The collective grid (step S5): its shares of the simulated time since it last acted, and this frame's own seconds.
    simFrame.gridPicShare = plan.grid ? HairGridPicShare(state.sim.gridPic, static_cast<float>(gridSeconds)) : 0.0f;
    simFrame.gridPressureStep = plan.grid ? (std::max)(state.sim.gridPressure, 0.0f) * static_cast<float>(gridSeconds) : 0.0f;
    simFrame.gridThreshold = (std::max)(state.sim.gridThreshold, 0.0f);
    // Step S10d: whether points held by a collider take no PIC change.
    simFrame.gridFlags = state.sim.gridPicSkipHeld ? HAIR_SIM_GRID_SKIP_HELD : 0u;
    simFrame.gridFrameSeconds = state.sim.frameSeconds > 0.0f ? state.sim.frameSeconds : inputs.deltaSeconds;
    if (plan.grid) state.gridPendingSeconds = 0.0;
    // Step S9: the far tier's shape pull (the fast solver's), and sleep: its speed, the quiet steps it takes, and whether
    // every guide wakes this frame (a control changed) or none can sleep (a gust on a wind: the wind changes every frame).
    simFrame.fastShapeCompliance = state.sim.shapeCompliance;
    simFrame.sleepSpeed = (std::max)(state.sim.sleepSpeed, 0.0f);
    simFrame.sleepControl = std::clamp(static_cast<std::uint32_t>(std::ceil(state.sim.sleepSeconds / (std::max)(state.sim.stepSeconds, 1.0e-4f))), 1u,
        HAIR_SIM_SLEEP_STEPS_MASK);
    if (!(state.sim == state.sleepReference)) simFrame.sleepControl |= HAIR_SIM_SLEEP_WAKE_ALL;
    if (state.sim.gustAmplitude > 0.0f && Length(state.sim.wind) > 0.0f) simFrame.sleepControl |= HAIR_SIM_SLEEP_GUSTY;
    state.sleepReference = state.sim;
    simFrame.dragModel = static_cast<std::uint32_t>(state.sim.dragModel);
    simFrame.windSource = static_cast<std::uint32_t>(state.sim.windSource);
    simFrame.proceduralWindSpeed = (std::max)(state.sim.proceduralWindSpeed, 0.0f);
    // Stage 4 M1: shielding and the drag in the solve's mass, with the physical drag only (the rate's arithmetic is unchanged).
    const bool physicalDrag = state.sim.dragModel == HairDragModel::Physical;
    simFrame.airShieldScale = physicalDrag && state.sim.shielding ? (std::max)(state.sim.shieldScale, 0.0f) : 0.0f;
    simFrame.airKinematicViscosity = state.sim.medium.viscosity / (std::max)(state.sim.medium.density, 1.0e-6f);
    simFrame.airDensity = state.sim.medium.density;
    // Stage 4 M2: the local air field's solver and sleep.
    simFrame.airVorticity = state.sim.airVorticity;
    simFrame.airPressureIterations = state.sim.airPressureIterations;
    simFrame.airOverRelaxation = state.sim.airOverRelaxation;
    simFrame.airSleepSpeed = state.sim.airSleepSpeed;
    simFrame.airSponge = (std::max)(state.sim.airSponge, 0.0f); // stage 4 M3
    simFrame.airFlags = (physicalDrag && state.sim.dragInSolve ? HAIR_SIM_AIR_DRAG_IN_SOLVE : 0u) |
        (physicalDrag && state.sim.airflow && state.sim.airPorous ? HAIR_SIM_AIR_POROUS : 0u) | // stage 4 M3
        (physicalDrag && state.sim.exposure < 0.0f ? HAIR_SIM_AIR_GUIDE_EXPOSURE : 0u); // step S10a
    simFrame.testFlags = (state.sim.countTunnels ? HAIR_SIM_TEST_COUNT_TUNNELS : 0u) | (state.sim.rodSagFree ? 0u : HAIR_SIM_TEST_PLAIN_REST) | (state.sim.fastSagFree ? 0u : HAIR_SIM_TEST_FAST_PLAIN_REST) |
        (state.sim.rodStick ? 0u : HAIR_SIM_TEST_NO_STICK) | (state.sim.rodFrictionSolve ? HAIR_SIM_TEST_FRICTION_SOLVE : 0u) |
        (state.sim.rodGuarded ? HAIR_SIM_TEST_GUARDED : 0u) | // step S10a
        (state.sim.rodFieldFaces ? HAIR_SIM_TEST_FIELD_FACES : 0u) | // step S10e
        (state.sim.rodGoalOutside ? HAIR_SIM_TEST_GOAL_OUTSIDE : 0u) | (state.sim.rodFrameVelocity ? HAIR_SIM_TEST_FRAME_VELOCITY : 0u) | // step S12a
        (state.sim.rodSegmentContact ? HAIR_SIM_TEST_SEGMENT_CONTACT : 0u) | (state.sim.rodSegmentContactPost ? HAIR_SIM_TEST_SEGMENT_CONTACT_POST : 0u) | // step S12c
        (state.sim.broadCheck ? HAIR_SIM_TEST_BROAD_CHECK : 0u) | // step S11b
        // Steps S16b-S16d: the two early-outs only in a frame whose guides are sorted (where the kernel's groups outnumber the GPU's).
        (plan.teamOrder && state.sim.rodFramesSettle ? HAIR_SIM_TEST_FRAMES_SETTLE : 0u) | (plan.teamOrder && state.sim.rodStretchSkip ? HAIR_SIM_TEST_STRETCH_SKIP : 0u);
    upload(state.buffers->simFrame, 0u, &simFrame, sizeof(simFrame));
    if (state.traceHeaderPending) {
        // A trace starts from an empty buffer: its header, read by the simulate pass from this frame on.
        upload(state.buffers->simTrace, 0u, state.traceHeader.data(), state.traceHeader.size() * sizeof(std::uint32_t));
        state.traceHeaderPending = false;
    }
    if (simulating) {
        // The frame's metrics start from nothing measured; the smallest collider distance starts at all ones.
        std::vector<std::uint32_t> metrics(state.instances.size() * HAIR_SIM_METRIC_COUNT, 0u);
        for (std::size_t index = 0u; index < state.instances.size(); ++index) {
            metrics[index * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_COLLIDER_DISTANCE] = 0xFFFFFFFFu;
            metrics[index * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_STRAND_COLLIDER_DISTANCE] = 0xFFFFFFFFu;
            metrics[index * HAIR_SIM_METRIC_COUNT + HAIR_SIM_METRIC_BROAD_CLOSEST] = 0xFFFFFFFFu; // step S11b
        }
        upload(state.buffers->simMetrics, 0u, metrics.data(), metrics.size() * sizeof(std::uint32_t));
        std::vector<XMFLOAT4X4> previous(state.instances.size());
        for (std::size_t index = 0u; index < state.instances.size(); ++index) previous[index] = state.instances[index].simPreviousModel;
        upload(state.buffers->simPrevious, 0u, previous.data(), previous.size() * sizeof(XMFLOAT4X4));
        // Step S11d: the entities colliders follow, from HairCapacities::instances on (HairSceneColliderGPU::previousRow).
        if (!state.colliderEntities.empty()) {
            previous.resize(state.colliderEntities.size());
            for (std::size_t row = 0u; row < state.colliderEntities.size(); ++row) previous[row] = state.colliderEntities[row].simPreviousModel;
            upload(state.buffers->simPrevious, static_cast<std::size_t>(state.capacities.instances) * sizeof(XMFLOAT4X4), previous.data(),
                previous.size() * sizeof(XMFLOAT4X4));
        }
    }

    HairFrameGPU frame{};
    frame.frameNumber = static_cast<std::uint32_t>(frameNumber);
    frame.lodErrorPixels = state.lod.errorPixels;
    frame.maxWidthScale = state.lod.maxWidthScale;
    frame.minDetail = state.lod.minDetail;
    frame.forceDetail = state.lod.forceDetail;
    frame.segmentPixels = state.lod.segmentPixels;
    frame.visibleClusterCapacity = state.capacities.visibleClusters;
    frame.poolVertexCapacity = state.capacities.poolVertices;
    frame.coverageMode = static_cast<std::uint32_t>(state.lod.coverage);
    frame.coverageAccumulate = state.lod.accumulateCoverage || state.debugView == HairDebugView::Coverage ? 1u : 0u;
    frame.detailExponent = state.lod.detailExponent;
    frame.renderPath = static_cast<std::uint32_t>(state.render.path);
    frame.depthAlpha = state.render.depthAlpha;
    frame.coverageSaturation = state.render.coverageSaturation;
    frame.reactiveStrength = state.render.reactiveMask ? state.render.reactiveStrength : 0.0f;
    frame.reactivePixels = state.render.reactivePixels;
    frame.ambientScale = state.render.ambient;
    frame.lightLookup = static_cast<std::uint32_t>(state.render.lights);
    // The coverage rule is both rasterizers': they give the composite the same pixel.
    if (state.render.path == HairRenderPath::Layered && state.render.opaqueCoverage) frame.rasterFlags |= HAIR_RASTER_FLAG_OPAQUE_COVERAGE;
    if (plan.rasterCulled) {
        frame.rasterFlags |= HAIR_RASTER_FLAG_CULLED;
        if (state.rasterCulledFrames <= 3u) frame.rasterFlags |= HAIR_RASTER_FLAG_HOLD_DETAIL;
        // A strand hides what is behind it only while it also saturates the coverage: the composite must not see the difference.
        if (state.render.opaqueCoverage && state.render.occludeOpaque) frame.rasterFlags |= HAIR_RASTER_FLAG_OCCLUDE_OPAQUE;
        if (state.render.occludeSaturated) frame.rasterFlags |= HAIR_RASTER_FLAG_OCCLUDE_SATURATED;
        if ((static_cast<std::uint32_t>(state.render.firstPass) & 1u) != 0u) frame.rasterFlags |= HAIR_RASTER_FLAG_FIRST_PREVIOUS;
        if ((static_cast<std::uint32_t>(state.render.firstPass) & 2u) != 0u) frame.rasterFlags |= HAIR_RASTER_FLAG_FIRST_PREFIX;
        if (state.render.rasterProfile) frame.rasterFlags |= HAIR_RASTER_FLAG_PROFILE;
        if (!state.render.latePass) frame.rasterFlags |= HAIR_RASTER_FLAG_SKIP_LATE;
    }
    frame.rasterItemCapacity = state.capacities.rasterItems;
    frame.saturationUnits = static_cast<std::uint32_t>(state.render.saturation * HAIR_COVERAGE_UNIT);
    frame.hiddenDetail = state.render.hiddenDetail;
    frame.detailRateUp = state.render.detailRateUp;
    frame.hintDecay = std::clamp(state.render.hintDecay, 0.0f, 0.99f);
    frame.detailRateDown = state.render.detailRateDown;
    frame.guideView = state.debugView == HairDebugView::Guides ? 1u : 0u;
    frame.pgiFlags = state.sim.pgi && (!state.sim.pgiAlternate || (frameNumber & 1u) != 0u) ? HAIR_PGI_FLAG_ENABLED : 0u;
    frame.pgiFlags |= (state.sim.pgiFrames ? HAIR_PGI_FLAG_FRAMES : 0u) | (state.sim.pgiFast ? HAIR_PGI_FLAG_FAST : 0u);
    frame.pgiDrift = std::clamp(state.sim.pgiDrift, 0.0f, 1.0f);
    frame.pgiPenalty = (std::max)(state.sim.pgiPenalty, 0.0f);
    frame.pgiMargin = state.sim.pgiMargin;
    frame.pgiNearLevels = (std::max)(state.sim.pgiNearLevels, 0.0f);
    frame.clusterSeenCapacity = state.capacities.clusterStamps;
    // The debug views that show one part of the response alone, and those of the density volume.
    switch (state.debugView) {
    case HairDebugView::LobeR: frame.shadeMask = HAIR_LOBE_R; break;
    case HairDebugView::LobeTT: frame.shadeMask = HAIR_LOBE_TT; break;
    case HairDebugView::LobeTRT: frame.shadeMask = HAIR_LOBE_TRT; break;
    case HairDebugView::Environment: frame.shadeMask = HAIR_SHADE_ENVIRONMENT; break;
    case HairDebugView::Direct: frame.shadeMask = HAIR_LOBE_ALL; break;
    case HairDebugView::Transmittance: frame.shadeMask = HAIR_SHADE_ALL | (HAIR_SHADE_DEBUG_TRANSMITTANCE << HAIR_SHADE_DEBUG_SHIFT); break;
    case HairDebugView::FibreCount: frame.shadeMask = HAIR_SHADE_ALL | (HAIR_SHADE_DEBUG_FIBRE_COUNT << HAIR_SHADE_DEBUG_SHIFT); break;
    case HairDebugView::ScatterGlobal: frame.shadeMask = HAIR_LOBE_ALL | (HAIR_SHADE_DEBUG_SCATTER_GLOBAL << HAIR_SHADE_DEBUG_SHIFT); break;
    case HairDebugView::ScatterLocal: frame.shadeMask = HAIR_LOBE_ALL | (HAIR_SHADE_DEBUG_SCATTER_LOCAL << HAIR_SHADE_DEBUG_SHIFT); break;
    case HairDebugView::VertexDensity: frame.shadeMask = HAIR_SHADE_ALL | (HAIR_SHADE_DEBUG_DENSITY << HAIR_SHADE_DEBUG_SHIFT); break;
    default: frame.shadeMask = HAIR_SHADE_ALL; break;
    }
    // The density volumes, when this frame planned any rows (PlanVolumes).
    if (plan.volumeRows != 0u) {
        frame.volumeFlags = HAIR_VOLUME_FLAG_ENABLED | (state.volume.dualScattering ? HAIR_VOLUME_FLAG_DUAL_SCATTERING : 0u) |
            (state.volume.trilinear ? HAIR_VOLUME_FLAG_TRILINEAR : 0u) | (state.volume.jitterPerFrame ? HAIR_VOLUME_FLAG_JITTER_FRAME : 0u);
    }
    frame.volumeSteps = state.volume.steps;
    frame.volumeEnvironmentSteps = state.volume.environmentSteps;
    frame.volumeBias = state.volume.bias;
    frame.volumeDensityFactor = state.volume.densityFactor;
    frame.volumeScalpDepth = state.volume.scalpDepth;
    frame.volumeInstanceCount = plan.volumeRows;
    // Shadow casting, when this frame draws hair into the shadow map (PlanShadows).
    if (plan.shadows) {
        frame.shadowFlags = HAIR_SHADOW_FLAG_ENABLED | (state.shadows.coverage == HairShadowCoverage::Temporal ? HAIR_SHADOW_FLAG_TEMPORAL : 0u) |
            (state.shadows.coverage == HairShadowCoverage::Opaque ? HAIR_SHADOW_FLAG_OPAQUE : 0u);
    }
    frame.shadowDetailScale = state.shadows.detailScale;
    frame.shadowForceDetail = state.shadows.forceDetail;
    frame.shadowClusterCapacity = state.capacities.shadowClusters;
    frame.shadowPoolCapacity = state.capacities.shadowPoolVertices;
    frame.shadowReceiverBias = state.shadows.receiverBias;
    upload(state.buffers->frameState, 0u, &frame, sizeof(frame));
    // The frame's counters start at zero. A frozen selection keeps its counters with its list.
    static constexpr std::uint32_t zeros[HAIR_COUNTER_COUNT] = {};
    const std::uint32_t firstReset = plan.select || plan.instances.empty() ? HAIR_COUNTER_SELECTION_FIRST : HAIR_COUNTER_RASTER_FIRST;
    // The visible-instance bits are the selection's too, and sit after the raster counters.
    const std::uint32_t resetEnd = firstReset == HAIR_COUNTER_SELECTION_FIRST ? HAIR_COUNTER_COUNT : HAIR_COUNTER_INSTANCE_MASK_FIRST;
    upload(state.buffers->counters, firstReset * sizeof(std::uint32_t), zeros, (resetEnd - firstReset) * sizeof(std::uint32_t));
    upload(state.buffers->counters, HAIR_COUNTER_FRAME_FIRST * sizeof(std::uint32_t), zeros,
        (HAIR_COUNTER_SELECTION_FIRST - HAIR_COUNTER_FRAME_FIRST) * sizeof(std::uint32_t));

    if (plan.instances.empty()) return;
    if (plan.probe) {
        // The probe pass counts its rows from zero.
        upload(state.buffers->probe, 0u, zeros, sizeof(std::uint32_t));
        state.RequestProbe(m_state);
    }
    if (state.continuousCounters || (state.counterReadbackWanted && !state.counterReadbackInFlight)) {
        state.RequestCounterReadback(m_state, inputs, plan.select);
    }
    if (checking) state.RequestSelfCheck(m_state, frameNumber, std::move(expected));
    if (!state.dumpRequests.empty()) state.RequestDumps(m_state, frameNumber);
    // Also while no instance is simulated: the metrics then say so.
    // (Step S11b: every frame while the broad phase is checked.)
    if (simulating && (state.continuousCounters || state.sim.broadCheck || (state.simReadbackWanted && !state.simReadbackInFlight))) {
        state.RequestSimMetricsReadback(m_state, frameNumber);
    }
    // Step S15a: the split kernels' parts, every frame they run (cleared as the frame starts).
    if (plan.split) {
        upload(state.buffers->splitRounds, 0u, zeros, 4u * sizeof(std::uint32_t));
        if (!state.splitReadbackInFlight) state.RequestSplitReadback(m_state);
    }
}

void HairRuntime::State::RequestSplitReadback(const std::shared_ptr<State>& self)
{
    auto* readbacks = br::GetReadbackCaptureService();
    if (!readbacks) return;
    splitReadbackInFlight = true;
    readbacks->RequestReadbackCaptureAfterGraph(buffers->splitRounds.get(), {}, [state = std::weak_ptr<State>(self)](br::ReadbackCaptureResult&& result) {
        const auto locked = state.lock();
        if (!locked) return;
        std::scoped_lock lock(locked->mutex);
        locked->splitReadbackInFlight = false;
        std::uint32_t rows[2] = {};
        if (result.data.size() < sizeof(rows)) return;
        std::memcpy(rows, result.data.data(), sizeof(rows));
        locked->splitPartsHistory[locked->splitPartsCursor++ % locked->splitPartsHistory.size()] = rows[0];
        locked->simStatus.splitPartsSeen = rows[0];
        locked->simStatus.splitFinishGroups = rows[1];
    });
}

} // namespace br::hair
