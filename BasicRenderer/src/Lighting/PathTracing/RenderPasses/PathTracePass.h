#pragma once

#include "Integrations/Terrain/BrTerrain.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>

#include "BuiltinResources.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Camera/Lens/LensManager.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Render/PassBuilders.h"
#include <BasicRenderer/Pipeline/PipelineDesc.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "Runtime/Settings/SettingsManager.h"
#include <ORGClusterLOD/Runtime/CLodRayTracing.h>
#include "Pipeline/PipelineState/RtShaderTable.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Pipeline/PassSupport/PassRevision.h"
#include <cstring>
#include <ORGClusterLOD/RootConstants/clodRayTracingSetupRootConstants.h>
#include <ORGMaterials/ClosureLighting.h>
#include <ORGMaterials/Materials.h>
#include "Lighting/PathTracing/PathTracePrograms.h"
#include <spdlog/spdlog.h>

// The state object, its shader table and the dispatch arguments. The two passes share them: PathTraceArgsPass writes the
// arguments that PathTracePass launches, and the arguments name the table's records.
struct PathTraceState {
    RayTracingPipelineRecipe recipe;
    std::shared_ptr<org::Buffer> arguments;
    std::mutex mutex;
    std::shared_ptr<const br::render::RtShaderTable> table;
    // What accumulated samples depend on. Averaging across a change would keep what is no longer there. The settings that
    // change the image are in entry 5, the camera's view and unjittered projection in 6, and pathTracingCameraModelHash
    // (whatever else shapes primary rays, such as a lens) mixed with tableCodeHash in 7.
    std::array<uint64_t, 14> accumulationScene{};
    // Frames traced since the last restart: the accumulation buffer's alpha once they have executed. Read under mutex.
    uint64_t accumulatedFrames = 0u;
    uint64_t accumulationRestarts = 0u;
    // RGBA32F, rgb the running average and a the sample count. Null unless pathTracingAccumulate was on at graph build.
    std::shared_ptr<org::PixelBuffer> accumulation;
    // The physical lens, whose published state's shader defines (a polynomial lens's generated code) join the recipe.
    std::shared_ptr<br::lens::LensManager> lens;
    // The table this frame's passes use (the arguments pass and the trace pass must agree), chosen once per frame, and a
    // hash of the lens code the table's pipeline was compiled with (0: none), which accumulation depends on.
    uint64_t tableFrame = ~0ull;
    uint64_t tableCodeHash = 0u;
    std::shared_ptr<const br::render::RtShaderTable> frameTable;
    // The lens publication and pipeline cache generation the table was last found current for, with the pipeline it wanted:
    // while both are the same, the next frame takes the table without copying the recipe and looking the pipeline up (about
    // 6 us of the path traced Shading update per frame). Shader reloads advance the generation.
    std::shared_ptr<const br::lens::LensPublishedState> cachedPublished;
    uint64_t cachedGeneration = ~0ull;
    bool cachedWanted = false;
    // Material programs' hit groups (PathTracePrograms.h): the programs' revision the table was last found current for, the
    // library the table was made from (its programs' closest hits take their slots from it), and whether it has program groups.
    std::shared_ptr<br::render::PathTracePrograms> programs = std::make_shared<br::render::PathTracePrograms>();
    uint64_t cachedPrograms = ~0ull;
    uint64_t tableLibrary = 0u;
    bool tablePrograms = false;
    bool tableHasProxy = false;
    // The frame the programs' group words were last uploaded (UploadGroups). The upload lands in a later frame, so a table made
    // with new words traces nothing for two frames: hits would otherwise read the old words and end in the unbound hit
    // (stages 14b, 14c). Accumulation does not count those frames.
    uint64_t groupsUploadFrame = ~0ull;

    // The table for this frame. The pipeline the published lens needs compiles on a worker: until it exists the last table
    // stays (its shader traces the surfaces for a polynomial it wasn't compiled with). Null until any has compiled. The state
    // object with the material programs' hit groups is built in the background too: until it exists, the last table made from
    // the same library stays (PathTracePrograms.h).
    bool WordsLanded(uint64_t frame) const { return groupsUploadFrame == ~0ull || frame - groupsUploadFrame >= 2u; }

    std::shared_ptr<const br::render::RtShaderTable> CurrentTable(uint64_t frame);
    // Whether this frame's table has material programs' hit groups (kPathTraceProgramGroupsSlot binds only then).
    bool FrameTableHasPrograms() {
        std::scoped_lock lock(mutex);
        return frameTable && frameTable == table && tablePrograms;
    }
};

// The material programs' group table's root constant (pathTrace.lib.hlsl: PATH_TRACE_PROGRAM_GROUPS).
inline constexpr uint32_t kPathTraceProgramGroupsSlot = 21u;
// OP10.9: the dielectric table's descriptor (pathTrace.lib.hlsl SLAB_TABLE_DIELECTRIC_DESCRIPTOR): the library already names 64
// resources, the root constants' limit, so this one travels as a descriptor index.
inline constexpr uint32_t kPathTraceDielectricTableSlot = 22u;
// pathTrace.lib.hlsl PATH_TRACE_FLAG_SUBSURFACE_FALLBACK (OP10.6): BasicRenderer's own bit of CLOD_RT_PT_FLAGS, above CLod's, set for
// pathTracingSubsurfaceMode's fallback (PathTracePrograms.h).
inline constexpr uint32_t kPathTraceFlagSubsurfaceFallback = 1u << 16;
// pathTrace.lib.hlsl PATH_TRACE_FLAG_SUBSURFACE_WALK (OP10.7): the full random walk (the reference) instead of the hybrid estimator.
inline constexpr uint32_t kPathTraceFlagSubsurfaceWalk = 1u << 17;

// The path tracer's state: its pipeline recipe (the library, its hit groups and defines) and dispatch arguments.
std::shared_ptr<PathTraceState> MakePathTraceState();

struct PathTraceArgsFrameData {
    std::optional<rhi::RayTracingDispatchRaysArguments> arguments;
    bool operator==(const PathTraceArgsFrameData& other) const {
        if (arguments.has_value() != other.arguments.has_value()) return false;
        return !arguments || std::memcmp(&*arguments, &*other.arguments, sizeof(rhi::RayTracingDispatchRaysArguments)) == 0;
    }
};

struct PathTraceArgsBindings {
    br::PipelineState pipeline;
    org::DeclaredViewToken output;
};

// Writes what TraceRaysIndirect reads. Always the whole screen today. A GPU-written count is where dispatching only some
// pixels or tiles would start.
class PathTraceArgsPass
    : public org::TypedRenderGraphPass<PathTraceArgsPass, PathTraceArgsFrameData, PathTraceArgsBindings> {
public:
    explicit PathTraceArgsPass(std::shared_ptr<PathTraceState> state) : m_state(std::move(state)) {}

    PathTraceArgsBindings Declare(org::PassBuilder& builder) {
        PathTraceArgsBindings bindings{};
        bindings.pipeline = br::render::DeclarePipeline(br::render::ComputePipeline(L"Shaders/PathTracing/pathTraceDispatchArgs.hlsl",
            L"PathTraceDispatchArgsCS", "PathTrace.DispatchArgs.PSO"));
        bindings.output = builder.UnorderedAccess(m_state->arguments).View();
        m_pipeline = bindings.pipeline;
        return bindings;
    }

    // Kept recordings (M6 step 5): the frame's table is chosen here, each run (CurrentTable keeps it for the frame, so the
    // trace pass's Update gets the same one), and the arguments the revision names are made from it.
    // Staged recordings (M6 step 6): the values the revision names, taken without side effects (RenderGraphPass::TakeFrameValues).
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<uint64_t>& out) const {
        br::render::AppendPipelineRevision(out, m_pipeline);
        out.push_back(reinterpret_cast<uintptr_t>(m_table.get()));
        if (!m_frame.arguments) return;
        constexpr size_t kWords = sizeof(rhi::RayTracingDispatchRaysArguments) / sizeof(uint64_t);
        std::array<uint64_t, kWords> words{};
        std::memcpy(words.data(), &*m_frame.arguments, sizeof(words));
        out.insert(out.end(), words.begin(), words.end());
    }

    PathTraceArgsFrameData Prepare(const PathTraceArgsBindings&, const org::PassPrepareContext&) const { return m_frame; }

    static void Record(const PathTraceArgsBindings& bindings, const PathTraceArgsFrameData& frame, org::PassRecordContext& recording);

private:
    std::shared_ptr<PathTraceState> m_state;
    br::PipelineState m_pipeline;
    std::shared_ptr<const br::render::RtShaderTable> m_table;
    PathTraceArgsFrameData m_frame{};
};

// One run's values. Update makes them each run (the frame number, the accumulation restart, the table).
struct PathTraceRun {
    std::shared_ptr<org::clod::ICLodRayTracingScene> system;
    std::shared_ptr<const br::lens::LensPublishedState> lens; // The physical lens this frame traces through; inactive is a pinhole.
    std::shared_ptr<const br::render::RtShaderTable> table;
    bool programs = false; // The table has material programs' hit groups.
    uint32_t frame = 0u;
    uint32_t maxBounces = 2u;
    uint32_t flags = 0u;
    uint32_t sampleLimit = 0u;
};

// What Record bakes (M6 step 9c: the pass is recorded ahead and kept). The frame number is the per-frame buffer's
// (pathTrace.lib.hlsl), and the accumulation restart is in the flags only when the pass accumulates, so a still camera replays
// an accumulating trace and any camera replays the default one. The revision names the rest.
struct PathTraceFrameData {
    std::shared_ptr<org::clod::ICLodRayTracingScene> system;
    std::shared_ptr<const br::render::RtShaderTable> table;
    uint32_t maxBounces = 0u;
    uint32_t flags = 0u;
    uint32_t sampleLimit = 0u; // pathTracingSampleLimit: accumulation stops there.
    bool programs = false;
    bool hasTlas = false;
    uint32_t tlasSrv = 0u, clasInfoSrv = 0u, instanceRowsSrv = 0u, watchUav = 0u, watchBright = 0u;
    bool operator==(const PathTraceFrameData&) const = default;
};

struct PathTraceBindings {
    br::PipelineState clearPipeline; // The pixel watch's.
    org::ResourceBindingToken arguments;
    org::DeclaredViewToken output, baseColor, normalRoughness, motion, projectedDepth, accumulation, specularAlbedo, specularHitDistance;
    org::DeclaredViewToken programGroups; // PathTracePrograms' group table.
    org::DeclaredViewToken dielectricTable; // Materials::Slab::DielectricAlbedo (kPathTraceDielectricTableSlot).
    bool hasAccumulation = false;
    bool hasRayReconstructionGuides = false;
    // The RVT is declared only when the pipeline recipe has terrain RVT. Without it the terrain program's RVT slots bind as
    // absent, as material evaluation's do.
    bool terrainRvt = false;
};

// Replaces raster, material evaluation and deferred lighting. Everything after it reads HDRColorTarget as usual.
class PathTracePass : public org::TypedRenderGraphPass<PathTracePass, PathTraceFrameData, PathTraceBindings> {
public:
    PathTracePass(std::shared_ptr<PathTraceState> state, std::shared_ptr<org::clod::ICLodRayTracingScene> system, std::shared_ptr<org::ResourceGroup> slabs,
        bool terrainRvt, bool rayReconstruction, std::shared_ptr<br::lens::LensManager> lens = {});

    PathTraceBindings Declare(org::PassBuilder& builder);

    void Update(const org::UpdateExecutionContext& execution) override {
        const auto* context = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
        *m_run = context ? MakeRun(*context) : PathTraceRun{};
    }
    // The frame Update made (Revision is asked after Update).
    void Revision(std::vector<uint64_t>& out) const {
        const PathTraceFrameData frame = MakeFrame();
        out.push_back(reinterpret_cast<uintptr_t>(frame.system.get()));
        out.push_back(reinterpret_cast<uintptr_t>(frame.table.get()));
        out.push_back((uint64_t(frame.maxBounces) << 32u) | frame.flags);
        out.push_back((uint64_t(frame.hasTlas) << 32u) | frame.instanceRowsSrv);
        out.push_back((uint64_t(frame.tlasSrv) << 32u) | frame.clasInfoSrv);
        out.push_back((uint64_t(frame.watchUav) << 32u) | frame.watchBright);
        out.push_back((uint64_t(frame.programs) << 32u) | frame.sampleLimit);
    }

    PathTraceFrameData Prepare(const PathTraceBindings&, const org::PassPrepareContext&) const { return MakeFrame(); }

    PathTraceFrameData MakeFrame() const;

    PathTraceRun MakeRun(const UpdateContext& update) const;

    // The light tables' bytes, not their revision (PathTracePass.cpp).
    static uint64_t HashLightTables(const br::render::PublishedLightTableState& tables);

    static uint64_t HashCameraMatrices(const DirectX::XMMATRIX& view, const DirectX::XMMATRIX& projection);

    // BR_RT_PIXEL_WATCH_PICK="u,v;u,v" (up to CLOD_RT_WATCH_PICKS, in [0,1) of the render target): the pixels whose primary
    // hits the pixel watch records as CLOD_RT_WATCH_PICKED_HIT. Read once; CLOD_RT_PT_NO_DESCRIPTOR for none.
    static const std::array<uint32_t, CLOD_RT_WATCH_PICKS>& PixelWatchPicks();

    static void Record(const PathTraceBindings& bindings, const PathTraceFrameData& frame, org::PassRecordContext& recording);

private:
    std::shared_ptr<PathTraceState> m_state;
    std::shared_ptr<org::clod::ICLodRayTracingScene> m_system; // For its pixel watch's declaration; recording uses the frame's.
    std::shared_ptr<org::ResourceGroup> m_slabs;
    bool m_terrainRvt = false;
    bool m_rayReconstruction = false;
    std::shared_ptr<org::PixelBuffer> m_accumulation;
    std::shared_ptr<br::lens::LensManager> m_lens;
    std::shared_ptr<PathTraceRun> m_run = std::make_shared<PathTraceRun>();
};
