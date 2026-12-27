#include "Lighting/PathTracing/RenderPasses/PathTracePass.h"

#include "Runtime/Settings/RendererSettingsHelpers.h"
#include "Scene/Objects/MovedObjectRows.h"
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>

using br::runtime::renderer_settings::ReadEnvironmentString;

std::shared_ptr<const br::render::RtShaderTable> PathTraceState::CurrentTable(uint64_t frame) {
    std::scoped_lock lock(mutex);
    if (frame == tableFrame) return frameTable;
    tableFrame = frame;
    auto& manager = PSOManager::GetInstance();
    const auto published = lens ? lens->Published() : nullptr;
    const auto generation = manager.PipelineCacheGeneration();
    const uint64_t programRevision = programs->Revision();
    if (cachedWanted && table && published == cachedPublished && generation == cachedGeneration && programRevision == cachedPrograms) {
        frameTable = WordsLanded(frame) ? table : nullptr;
        return frameTable;
    }
    cachedWanted = false;
    RayTracingPipelineRecipe wanted = recipe;
    std::wstring code;
    if (published) {
        for (auto& define : br::lens::LensManager::ShaderDefines(*published)) wanted.defines.push_back(std::move(define));
        code = published->polynomialInclude;
    }
    const br::PipelineState* pipeline = manager.TryGetRayTracingPipeline(wanted);
    if (!pipeline && table) {
        frameTable = WordsLanded(frame) ? table : nullptr;
        return frameTable;
    }
    const bool found = pipeline != nullptr;
    if (!pipeline && !code.empty()) {
        pipeline = manager.TryGetRayTracingPipeline(recipe);
        code.clear();
    }
    if (!pipeline) {
        frameTable = nullptr;
        return frameTable;
    }
    // The programs' hit groups follow the base's four (PathTraceProgramGroup's records).
    const RayTracingPipelineRecipe& base = found ? wanted : recipe;
    br::render::PathTracePrograms::Selection selection = programs->Select(base, static_cast<uint32_t>(base.hitGroups.size()));
    bool complete = true;
    if (selection.programs != 0u) {
        if (const br::PipelineState* withPrograms = manager.TryGetRayTracingPipeline(selection.recipe)) {
            pipeline = withPrograms;
        } else {
            complete = false;
            if (table && tableLibrary == selection.library) {
                frameTable = WordsLanded(frame) ? table : nullptr;
                return frameTable;
            }
            const uint64_t library = selection.library;
            const bool proxy = selection.groupWords[0] != 0u;
            selection = {};
            selection.recipe = base;
            selection.groupWords.assign(1u, 0u);
            selection.library = library;
            selection.awaitingProxy = proxy;
        }
    }
    // Until the proxy's hit group is in a table, rows bound to programs would end in the unbound hit: no table yet,
    // so the pass traces nothing (stage 14b). The proxy's closest hit is a store hit, in the table about 1 s after the base.
    if (selection.awaitingProxy && selection.groupWords[0] == 0u && !(table && tableHasProxy)) {
        frameTable = nullptr;
        return frameTable;
    }
    if (!table || !table->IsCurrent(*pipeline)) {
        auto& device = DeviceManager::GetInstance();
        std::vector<std::string> hitGroups;
        for (const auto& group : selection.recipe.hitGroups) hitGroups.push_back(group.name);
        table = br::render::RtShaderTable::Create(device.GetDevice(), device.GetRayTracingFeatures(), *pipeline,
            { selection.recipe.GroupNames(), "PathTraceRayGen", { "PathTraceRadianceMiss", "PathTraceShadowMiss" }, std::move(hitGroups) },
            "Path trace shader table");
        // Accumulation restarts when the programs' hit groups change what hits shade as.
        tableCodeHash = (code.empty() ? 0u : std::hash<std::wstring>{}(code)) ^ selection.key;
        if (tablePrograms || selection.programs != 0u) {
            spdlog::info("Path tracer: shader table with {} material program hit groups{}", selection.programs,
                selection.groupWords[0] != 0u ? ", the proxy's among them" : "");
        }
        tablePrograms = selection.programs != 0u;
        tableHasProxy = selection.groupWords[0] != 0u;
        tableLibrary = selection.library;
        programs->UploadGroups(selection.groupWords);
        groupsUploadFrame = frame;
    }
    cachedPrograms = programRevision;
    cachedWanted = found && complete;
    cachedPublished = published;
    cachedGeneration = generation;
    frameTable = WordsLanded(frame) ? table : nullptr;
    return frameTable;
}

std::shared_ptr<PathTraceState> MakePathTraceState() {
    auto state = std::make_shared<PathTraceState>();
    state->recipe.libraryPath = L"Shaders/PathTracing/pathTrace.lib.hlsl";
    state->recipe.shaders = {
        { rhi::ShaderStage::RayGen, "PathTraceRayGen" },
        { rhi::ShaderStage::Miss, "PathTraceRadianceMiss" },
        { rhi::ShaderStage::Miss, "PathTraceShadowMiss" },
        { rhi::ShaderStage::ClosestHit, "PathTraceUnboundClosestHit" },
        { rhi::ShaderStage::AnyHit, "PathTraceRadianceAnyHit" },
        { rhi::ShaderStage::AnyHit, "PathTraceShadowAnyHit" },
    };
    state->recipe.hitGroups = {
        // Every material shades in its program's group (PathTraceProgramGroup); a row with none ends its path.
        { "PathTraceGeneralRadiance", "PathTraceUnboundClosestHit", "PathTraceRadianceAnyHit" },
        { "PathTraceGeneralShadow", "", "PathTraceShadowAnyHit" },
    };
    // pathTrace.lib.hlsl: PathTracePayload, 32 words (PATH_TRACE_PAYLOAD_INTERIOR: OP10.4's interiors, OP10.6's subsurface medium,
    // OP10.9's wavelength), whether the scene's programs transmit or not (D136). A maximum, so a smaller layout would fit too.
    state->recipe.maxPayloadBytes = 128u;
    // The BVH's alpha-tested CLAS may carry opacity micromaps (ICLodRayTracingSystem::RequestOpacityMicromaps), where the
    // device has them: a pipeline that allows them can't be created below ray tracing tier 1.2.
    if (DeviceManager::GetInstance().GetRayTracingFeatures().opacityMicromap) {
        state->recipe.flags = static_cast<rhi::RayTracingPipelineFlags>(state->recipe.flags | rhi::RTPipeline_AllowOpacityMicromaps);
    }
    // The pixel watch (pathTracingWatch.hlsli) costs registers even when off, so it is compiled only when asked for.
    // ORGCLOD_RT_PIXEL_WATCH=<luminance> (above 0) turns it on (PathTraceWatchRequested; the programs' closest hits get it too).
    if (br::render::PathTraceWatchRequested()) {
        state->recipe.defines.emplace_back(L"PATH_TRACE_WATCH", L"1");
    }
    // The ray hit test's variant (CLodRtHitDefines: the material program table's coverage dispatch, OP6.3c2), for the any-hit
    // shaders and the inline shadow rays. Ahead of the lens's defines (CurrentTable), as the preprocess compiles the library
    // (PrecompilePathTraceProgramLibraries). A new dispatch rebuilds the graph, which makes a new state.
    for (auto& define : br::render::CLodRtHitDefines()) state->recipe.defines.emplace_back(std::move(define.name), std::move(define.value));
    // The provider resource sets the passes declare (BrProviderResources.h, OP8.2): the library's slot scan names their resources,
    // so a program's closest hit that reads them finds them in its slot list. After the coverage dispatch's, as the preprocess
    // compiles it. A new set rebuilds the graph, which makes a new state.
    for (auto& define : br::render::BrProviderResources()->slotDefines) state->recipe.defines.emplace_back(std::move(define.name), std::move(define.value));
    // Whether any program of the scene transmits (pathTrace.lib.hlsl PATH_TRACE_SCENE_TRANSMITS, D136): ray generation's interiors,
    // random walk and dispersion only then. After the slot defines, as the preprocess compiles it; a change rebuilds the graph
    // (RendererFrameUpdate.cpp).
    state->recipe.defines.emplace_back(br::render::kPathTraceSceneTransmitsDefine, br::render::PathTraceSceneTransmits() ? L"1" : L"0");
    state->recipe.debugName = "PathTrace.PSO";
    state->arguments = org::clod::CreateAliasedUnmaterializedRawBuffer(sizeof(rhi::RayTracingDispatchRaysArguments), true, false);
    state->arguments->SetName("Path trace dispatch arguments");
    return state;
}

void PathTraceArgsPass::TakeFrameValues(const org::UpdateExecutionContext& execution) {
    PathTraceArgsFrameData frame{};
    const auto* context = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
    m_table.reset();
    if (context) {
        m_table = m_state->CurrentTable(context->frameNumber);
        if (m_table) frame.arguments = m_table->DispatchArguments(context->renderResolution.x, context->renderResolution.y);
    }
    m_frame = frame;
}

void PathTraceArgsPass::Record(const PathTraceArgsBindings& bindings, const PathTraceArgsFrameData& frame, org::PassRecordContext& recording) {
    if (!frame.arguments) return;
    br::render::MiscConstants constants{};
    constexpr uint32_t kOutputSlot = 26u;
    constexpr uint32_t kWords = sizeof(rhi::RayTracingDispatchRaysArguments) / sizeof(uint32_t);
    static_assert(kWords == kOutputSlot);
    const auto words = std::bit_cast<std::array<uint32_t, kWords>>(*frame.arguments);
    for (uint32_t index = 0u; index < kWords; ++index) {
        constants[index] = words[index];
    }
    constants[kOutputSlot] = recording.Index(bindings.output);
    recording.BindComputePipeline(bindings.pipeline);
    br::render::PushMiscConstants(recording, constants);
    recording.Commands().Dispatch(1u, 1u, 1u);
}

PathTracePass::PathTracePass(std::shared_ptr<PathTraceState> state, std::shared_ptr<org::clod::ICLodRayTracingScene> system, std::shared_ptr<org::ResourceGroup> slabs,
    bool terrainRvt, bool rayReconstruction, std::shared_ptr<br::lens::LensManager> lens)
    : m_state(std::move(state)), m_system(std::move(system)), m_slabs(std::move(slabs)), m_terrainRvt(terrainRvt), m_rayReconstruction(rayReconstruction),
      m_lens(std::move(lens)) {
    if (m_lens) m_state->lens = m_lens;
    if (SettingsManager::GetInstance().getSettingGetter<bool>("pathTracingAccumulate")()) {
        const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
        org::TextureDescription description;
        description.contentLifetime = rhi::ContentLifetime::History;
        description.channels = 4;
        description.format = rhi::Format::R32G32B32A32_Float;
        description.hasSRV = description.hasUAV = true;
        description.imageDimensions.emplace_back(resolution.x, resolution.y, 0, 0);
        m_accumulation = org::PixelBuffer::CreateSharedUnmaterialized(description);
        m_accumulation->SetName("Path trace accumulation");
        m_state->accumulation = m_accumulation;
    }
}

PathTraceBindings PathTracePass::Declare(org::PassBuilder& builder) {
    PathTraceBindings bindings{};
    bindings.clearPipeline = br::render::DeclarePipeline(br::render::ComputePipeline(L"CLodShaders/rayTracingSceneBuild.hlsl", L"CLodRtClearCS",
        "PathTrace.ClearWatch.PSO"));
    builder.ConstantBuffer(Builtin::PerFrameBuffer);
    builder.ConstantBuffer(br::render::kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
    builder.ShaderResource(Builtin::CameraBuffer, Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases, Builtin::PerMaterialDataBuffer, kPerMaterialCoverageBuffer, Builtin::InstanceDrawRecordBuffer,
        Builtin::PerMeshInstanceBuffer, Builtin::PerInstanceTransformBuffer, Builtin::PerObjectBuffer, Builtin::Material::TextureStreamingMetadataBuffer,
        Builtin::CLod::MeshMetadata, Builtin::CLod::Groups, Builtin::CLod::GroupPageMap,
        Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
        Builtin::SkeletonResources::InverseBindMatrices, Builtin::SkeletonResources::BoneTransforms, Builtin::SkeletonResources::SkinningInstanceInfo,
        Builtin::NormalMatrixBuffer,
        Builtin::Light::InfoBuffer, Builtin::Light::ActiveLightIndices, Builtin::Environment::InfoBuffer,
        Builtin::Environment::IrradianceSHBuffer, // the bright cone (pathTracingLights.hlsli)
        Builtin::Noise::BlueNoise2D);
    // Every hit goes through the shared slab closure API (pathTracingBsdf.hlsli): the tables, no surface.
    ::org::materials::DeclareClosureLighting(builder, { .surface = false });
    // The physical lens (LensManager), declared whether or not it is on: the graph validates every name a shader uses.
    builder.ShaderResource(Builtin::RayTracing::LensData, Builtin::RayTracing::LensFocus);
    if (m_slabs) builder.ShaderResource(ResourceGroupResolver(m_slabs));
    // Primary hits ask for the mips they see. Nothing past them does: see pathTrace.lib.hlsl.
    builder.UnorderedAccess(Builtin::Material::TextureStreamingFeedbackBuffer);
    org::clod::DeclareCLodRayTracing(builder);
    if (m_system) m_system->DeclarePixelWatch(builder);
    bindings.terrainRvt = m_terrainRvt;
    // What the programs' providers read (BrProviderResources.h): the terrain program's, the terrain module's frame, material
    // rows and, with the RVT, its pages and requests.
    br::render::DeclareBrProviderResources(builder);
    bindings.arguments = builder.IndirectArguments(m_state->arguments);
    // Material programs' hit groups: the selection in ray generation and their closest hits (PathTracePrograms.h).
    br::render::PathTracePrograms::Declare(builder);
    bindings.programGroups = builder.ShaderResource(m_state->programs->Groups()).View();
    bindings.output = builder.UnorderedAccess(Builtin::Color::HDRColorTarget).View();
    bindings.baseColor = builder.UnorderedAccess(Builtin::Surface::BaseColorOpacity).View();
    bindings.normalRoughness = builder.UnorderedAccess(Builtin::Surface::NormalRoughness).View();
    bindings.motion = builder.UnorderedAccess(Builtin::Surface::Motion).View();
    bindings.projectedDepth = builder.UnorderedAccess(Builtin::PrimaryCamera::ProjectedDepthTexture).View();
    // With the pixel watch, Record copies it to a readback slice per frame: recorded at execution then.
    if (m_system && m_system->HasPixelWatch()) builder.RecordAtExecution();
    if (m_accumulation) {
        bindings.accumulation = builder.UnorderedAccess(m_accumulation).View();
        bindings.hasAccumulation = true;
    }
    if (m_rayReconstruction) {
        bindings.specularAlbedo = builder.UnorderedAccess(Builtin::RayTracing::SpecularAlbedo).View();
        bindings.specularHitDistance = builder.UnorderedAccess(Builtin::RayTracing::SpecularHitDistance).View();
        bindings.hasRayReconstructionGuides = true;
    }
    return bindings;
}

PathTraceFrameData PathTracePass::MakeFrame() const {
    PathTraceFrameData frame{};
    const PathTraceRun& run = *m_run;
    frame.system = run.system;
    frame.table = run.table;
    frame.maxBounces = run.maxBounces;
    frame.flags = run.flags;
    frame.sampleLimit = run.sampleLimit;
    frame.programs = run.programs;
    // The restart only matters to the accumulation (pathTrace.lib.hlsl).
    if (!m_accumulation) frame.flags &= ~CLOD_RT_PT_FLAG_RESTART_ACCUMULATION;
    if (frame.system) {
        std::scoped_lock lock(frame.system->FrameOperationMutex());
        frame.hasTlas = frame.system->HasTlas();
        frame.tlasSrv = frame.system->GetTlasSrv();
        frame.clasInfoSrv = frame.system->GetClasInfoSrv();
        frame.instanceRowsSrv = frame.system->GetInstanceRowsSrv();
        frame.watchUav = frame.system->GetPixelWatchUav();
        frame.watchBright = std::bit_cast<uint32_t>(frame.system->GetPixelWatchBright());
    }
    return frame;
}

PathTraceRun PathTracePass::MakeRun(const UpdateContext& update) const {
    const auto* context = &update;
    PathTraceRun frame{};
    frame.system = context->clodRayTracingSystem;
    frame.table = m_state->CurrentTable(context->frameNumber);
    frame.programs = m_state->FrameTableHasPrograms();
    frame.frame = static_cast<uint32_t>(context->frameNumber);
    auto& settings = SettingsManager::GetInstance();
    frame.maxBounces = settings.getSettingGetter<uint32_t>("pathTracingMaxBounces")();
    frame.sampleLimit = settings.getSettingGetter<uint32_t>("pathTracingSampleLimit")();
    const uint32_t reorderMode = settings.getSettingGetter<uint32_t>("pathTracingReorderMode")();
    frame.flags = (reorderMode >= 1u ? CLOD_RT_PT_FLAG_REORDER_SECONDARY : 0u) | (reorderMode >= 2u ? CLOD_RT_PT_FLAG_REORDER_PRIMARY : 0u);
    if (settings.getSettingGetter<bool>("pathTracingSunOnly")()) frame.flags |= CLOD_RT_PT_FLAG_SUN_ONLY;
    // 0 exact everywhere, 1 bounce and shadow rays use micromaps' 2-state guess, 2 every ray does.
    const uint32_t twoState = settings.getSettingGetter<uint32_t>("pathTracingOpacityMicromapTwoState")();
    if (twoState >= 1u) frame.flags |= CLOD_RT_PT_FLAG_OMM_2_STATE_SECONDARY;
    if (twoState >= 2u) frame.flags |= CLOD_RT_PT_FLAG_OMM_2_STATE_PRIMARY;
    // Subsurface (pathTracingSubsurfaceMode): the hybrid estimator, its local fallback or the full random walk.
    const uint32_t subsurface = settings.getSettingGetter<uint32_t>(br::render::kPathTracingSubsurfaceModeSetting)();
    if (subsurface == br::render::kPathTraceSubsurfaceFallback) frame.flags |= kPathTraceFlagSubsurfaceFallback;
    if (subsurface == br::render::kPathTraceSubsurfaceWalk) frame.flags |= kPathTraceFlagSubsurfaceWalk;
    if (m_lens) {
        // One atomic load: the lens is built and uploaded off this thread, and only a GPU-ready revision gets here.
        frame.lens = m_lens->Published();
        if (frame.lens->Active()) frame.flags |= CLOD_RT_PT_FLAG_LENS;
        if (context->hasPrimaryCamera) m_lens->NoteCamera(context->primaryCamera.fov, context->primaryCamera.aspect);
    }
    if (frame.system && frame.table) {
        const auto& stats = frame.system->GetStats();
        // The unjittered projection: a jittering upscaler moves the jittered one every frame, and the ray generator's own
        // subpixel offset already spreads accumulated samples over the pixel. The view is also compared on the GPU; it is
        // here too so that accumulatedFrames counts what the buffer's alpha does.
        const uint64_t camera = context->hasPrimaryCamera
            ? HashCameraMatrices(context->primaryCamera.info.view, context->primaryCamera.info.unjitteredProjection) : 0u;
        // What the samples see besides the camera: the RT scene, texture residency, the environment (its image and the
        // bright cone the SH pass finds), the lights and the published materials and terrain, and the modules' publications
        // (the material programs' rows and their per-instance and dynamic values). Any of them
        // changing mid-accumulation left a run-dependent number of samples of the old state in the image (BF-30).
        const auto* published = context->publishedRendererState.get();
        const auto fragment = [published](br::render::PublishedFragmentKind kind) {
            return published ? published->Fragment(kind).revision : 0ull;
        };
        // Where the instances are and what each one draws: the write sequences of the object buffers this frame binds, which move only
        // when a row is written. Not the whole object fragment or the poses, which wind and skinning move every frame: rays see
        // no skinned instance, and a tree in the wind at rest.
        const auto objects = published ? published->drawRecords.payload.Get<br::render::PublishedObjectBufferState>() : nullptr;
        const auto objectWrites = [&objects, context](std::uint64_t variant) {
            // Of the rows the frame has on the GPU: the version's, or newer for an object that moved since (MovedObjectUploadPass).
            const auto* moved = context->movedObjectRows ? context->movedObjectRows->Find(variant) : nullptr;
            if (moved && !moved->rows.empty()) return moved->contentSequence;
            const auto version = objects ? objects->FindVersion(variant) : nullptr;
            return version ? version->writeSequence : std::uint64_t{ 0 };
        };
        std::array<uint64_t, 16> scene = { stats.instances, stats.clustersInBvh, stats.clasBuildsTotal, stats.clasFreedTotal,
            context->materialTextureStreamingStats.totalResidentBytes, (uint64_t(frame.maxBounces) << 32u) | frame.flags,
            camera, settings.getSettingGetter<uint64_t>("pathTracingCameraModelHash")(), context->environmentRevision,
            context->lightTables ? HashLightTables(*context->lightTables) : 0ull, fragment(br::render::PublishedFragmentKind::Materials),
            fragment(br::render::PublishedFragmentKind::TextureImages), fragment(br::render::PublishedFragmentKind::Terrain),
            fragment(br::render::PublishedFragmentKind::Modules), objectWrites(br::render::kObjectInstanceTransformVariant),
            objectWrites(br::render::kObjectDrawRecordVariant) };
        // The lens's focus is per frame, outside the lens hash: the GPU restarts the frame it moves (LensFocusRestart), and this
        // word (the manual focus, or the autofocus epoch last read back) keeps accumulatedFrames from counting past that.
        if (m_lens && frame.lens && frame.lens->Active()) scene[7] ^= m_lens->FocusRestartKey() * 0x9E3779B97F4A7C15ull;
        std::scoped_lock lock(m_state->mutex);
        scene[7] ^= m_state->tableCodeHash; // CurrentTable writes it under the same mutex.
        if (scene != m_state->accumulationScene) {
            m_state->accumulationScene = scene;
            m_state->accumulatedFrames = 0u;
            ++m_state->accumulationRestarts;
            frame.flags |= CLOD_RT_PT_FLAG_RESTART_ACCUMULATION;
        }
        ++m_state->accumulatedFrames;
    }
    return frame;
}

// The light tables' bytes, not their revision: the light manager republishes them every frame, and a revision that moves
// each frame restarted accumulation each frame.
uint64_t PathTracePass::HashLightTables(const br::render::PublishedLightTableState& tables) {
    uint64_t hash = 14695981039346656037ull ^ tables.lightCount;
    for (const auto& image : tables.tableImages) {
        hash = (hash ^ (image ? image->size() : 0u)) * 1099511628211ull;
        if (!image) continue;
        for (const std::byte value : *image) hash = (hash ^ static_cast<uint8_t>(value)) * 1099511628211ull;
    }
    return hash;
}

uint64_t PathTracePass::HashCameraMatrices(const DirectX::XMMATRIX& view, const DirectX::XMMATRIX& projection) {
    // FNV-1a over the matrices' bits: any change at all restarts, and an unchanged camera rebuilds the same bits.
    uint64_t hash = 14695981039346656037ull;
    for (const DirectX::XMMATRIX* matrix : { &view, &projection }) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(matrix);
        for (size_t index = 0; index < sizeof(DirectX::XMMATRIX); ++index) {
            hash = (hash ^ bytes[index]) * 1099511628211ull;
        }
    }
    return hash;
}

// BR_RT_PIXEL_WATCH_PICK="u,v;u,v" (up to CLOD_RT_WATCH_PICKS, in [0,1) of the render target): the pixels whose primary
// hits the pixel watch records as CLOD_RT_WATCH_PICKED_HIT. Read once; CLOD_RT_PT_NO_DESCRIPTOR for none.
const std::array<uint32_t, CLOD_RT_WATCH_PICKS>& PathTracePass::PixelWatchPicks() {
    static const std::array<uint32_t, CLOD_RT_WATCH_PICKS> picks = [] {
        std::array<uint32_t, CLOD_RT_WATCH_PICKS> result;
        result.fill(CLOD_RT_PT_NO_DESCRIPTOR);
        const std::string pick = ReadEnvironmentString("BR_RT_PIXEL_WATCH_PICK").value_or(std::string{});
        const char* text = pick.c_str();
        for (uint32_t index = 0u; text && *text != '\0' && index < CLOD_RT_WATCH_PICKS;) {
            char* end = nullptr;
            const float u = std::strtof(text, &end);
            if (end == text || *end != ',') break;
            const char* next = end + 1;
            const float v = std::strtof(next, &end);
            if (end == next) break;
            const auto quantize = [](float value) { return uint32_t(std::clamp(value, 0.0f, 1.0f) * 65535.0f + 0.5f); };
            result[index++] = quantize(u) | (quantize(v) << 16u);
            text = *end == ';' ? end + 1 : end;
        }
        return result;
    }();
    return picks;
}

void PathTracePass::Record(const PathTraceBindings& bindings, const PathTraceFrameData& frame, org::PassRecordContext& recording) {
    if (!frame.system || !frame.table || !frame.hasTlas) return;
    std::scoped_lock lock(frame.system->FrameOperationMutex()); // The pixel watch's begin and end.
    br::render::MiscConstants constants{};
    constants[CLOD_RT_SEC_TLAS_SRV] = frame.tlasSrv;
    constants[CLOD_RT_SEC_CLAS_INFO_SRV] = frame.clasInfoSrv;
    constants[CLOD_RT_SEC_INSTANCE_ROWS_SRV] = frame.instanceRowsSrv;
    constants[CLOD_RT_SEC_OUTPUT_UAV] = recording.Index(bindings.output);
    constants[CLOD_RT_PT_MAX_BOUNCES] = frame.maxBounces;
    uint32_t flags = frame.flags;
    // A reference image can't lean on these, and a denoiser handles what they'd clean up.
    if (bindings.hasAccumulation) flags |= CLOD_RT_PT_FLAG_ACCUMULATE;
    if (!bindings.hasRayReconstructionGuides && !bindings.hasAccumulation) flags |= CLOD_RT_PT_FLAG_FIREFLY_CLAMP | CLOD_RT_PT_FLAG_ROULETTE;
    constants[CLOD_RT_PT_FLAGS] = flags;
    constants[CLOD_RT_PT_ACCUMULATION_UAV] = bindings.hasAccumulation ? recording.Index(bindings.accumulation) : CLOD_RT_PT_NO_DESCRIPTOR;
    constants[CLOD_RT_PT_BASE_COLOR_UAV] = recording.Index(bindings.baseColor);
    constants[CLOD_RT_PT_NORMAL_ROUGHNESS_UAV] = recording.Index(bindings.normalRoughness);
    constants[CLOD_RT_PT_MOTION_UAV] = recording.Index(bindings.motion);
    constants[CLOD_RT_PT_PROJECTED_DEPTH_UAV] = recording.Index(bindings.projectedDepth);
    constants[CLOD_RT_PT_SPECULAR_ALBEDO_UAV] = bindings.hasRayReconstructionGuides ? recording.Index(bindings.specularAlbedo) : CLOD_RT_PT_NO_DESCRIPTOR;
    constants[CLOD_RT_PT_SPECULAR_HIT_UAV] = bindings.hasRayReconstructionGuides ? recording.Index(bindings.specularHitDistance) : CLOD_RT_PT_NO_DESCRIPTOR;
    constants[CLOD_RT_PT_WATCH_UAV] = frame.watchUav;
    constants[CLOD_RT_PT_WATCH_BRIGHT] = frame.watchBright;
    constants[CLOD_RT_PT_SAMPLE_LIMIT] = frame.sampleLimit;
    const auto& picks = PixelWatchPicks();
    constants[CLOD_RT_PT_WATCH_PICK0] = picks[0];
    constants[CLOD_RT_PT_WATCH_PICK1] = picks[1];
    constants[CLOD_RT_PT_WATCH_PICK2] = picks[2];
    constants[CLOD_RT_PT_WATCH_PICK3] = picks[3];
    constants[kPathTraceProgramGroupsSlot] = frame.programs ? recording.Index(bindings.programGroups) : CLOD_RT_PT_NO_DESCRIPTOR;
    frame.system->RecordPixelWatchBegin(recording, bindings.clearPipeline);
    recording.Retain(frame.table);
    static constexpr std::string_view kRvtPrefixes[] = { org::terrain::kRvtResourcePrefix };
    org::PassRecordContext::BindOptions options{};
    if (!bindings.terrainRvt) options.absentPrefixes = kRvtPrefixes;
    recording.BindRayTracingPipeline(frame.table->Payload(), options);
    br::render::PushMiscConstants(recording, constants);
    recording.TraceRaysIndirect(frame.table->IndirectDesc(), bindings.arguments);
    frame.system->RecordPixelWatchEnd(recording);
}
