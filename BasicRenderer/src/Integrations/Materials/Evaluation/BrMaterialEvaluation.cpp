#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"

#include <array>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

#include <spdlog/spdlog.h>

#include <BasicRenderer/Diagnostics/OutputTypes.h>
#include <BasicRenderer/Diagnostics/TerrainRvtTelemetry.h>
#include <BasicRenderer/Extensions/IndirectCommand.h>
#include <Materials/Materials.h>
#include <Materials/MaterialsModule.h>
#include <Materials/SurfaceContract.h>
#include <SlabCore/MaterialHlsl.h>
#include <ORGModuleServices/Modules/ShaderInterfaceDeclare.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"
#include "Integrations/BrModuleShaderRoots.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/Materials/BrSurfaceNames.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include "Integrations/Materials/Programs/BrProgramHostInterface.h"
#include "Integrations/Materials/Programs/BrProviderResources.h"
#include "Integrations/Materials/Store/MaterialStateArtifacts.h"
#include "Integrations/Terrain/BrTerrain.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Resources/Buffers/Buffer.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "../shaders/PerPassRootConstants/visUtilRootConstants.h"

namespace br::render {
    namespace {
        using materials::evaluation::Frame;
        using materials::evaluation::HostBindings;
        using materials::evaluation::Stage;
        using materials::evaluation::ValueConstant;
        using materials::evaluation::ViewConstant;

        static_assert(sizeof(MaterialEvaluationIndirectCommand) == materials::evaluation::kCommandStride,
            "BasicRenderer's MaterialEvaluationIndirectCommand is the module's command layout");

        // The material evaluation passes' root constants: the module's classification, CLod's fetch and material resolve
        // options, and the program host's (materialsHostRootConstants.h). Each owner declares its slots; none may share one.
        static_assert((kMaterialsClassifyRootConstantMask & kCLodFetchRootConstantMask) == 0u
                && (kMaterialsClassifyRootConstantMask & kCLodMaterialResolveRootConstantMask) == 0u
                && (kMaterialsClassifyRootConstantMask & kMaterialsHostRootConstantMask) == 0u
                && (kCLodFetchRootConstantMask & kCLodMaterialResolveRootConstantMask) == 0u
                && (kCLodFetchRootConstantMask & kMaterialsHostRootConstantMask) == 0u
                && (kCLodMaterialResolveRootConstantMask & kMaterialsHostRootConstantMask) == 0u,
            "the material evaluation passes' root constant ranges overlap");
        // The module's compose constants (OP7.6) are past slot 31: a 64-bit mask.
        static_assert((kMaterialsOverlayRootConstantMask & (uint64_t{ kMaterialsClassifyRootConstantMask } | kCLodFetchRootConstantMask
                | kCLodMaterialResolveRootConstantMask | kMaterialsHostRootConstantMask)) == 0u,
            "the compose stages' root constants overlap the material evaluation passes' others");

        constexpr std::string_view kRvtPrefixes[] = { terrain::kRvtResourcePrefix };

        org::modules::IModuleHost& ModuleHost() {
            if (auto* host = clod::CLodModuleHost()) return *host;
            return BrDefaultModuleHost();
        }

        // The frame's context (an update's or a render's), its render resolution and its published material state.
        struct FrameContext {
            const UpdateContext* update = nullptr;
            bool present = false;
            DirectX::XMUINT2 resolution{};
            std::shared_ptr<const PublishedMaterialState> materials;
            const br::render::PublishedRendererState* published = nullptr;  // the frame's (its program storage's versions)
        };
        FrameContext ContextOf(const org::IHostExecutionData* hostData) {
            FrameContext context;
            context.update = hostData ? hostData->Get<UpdateContext>() : nullptr;
            const auto* render = hostData ? hostData->Get<RenderContext>() : nullptr;
            if (!context.update && !render) return context;
            context.present = true;
            context.resolution = context.update ? context.update->renderResolution : render->renderResolution;
            const auto& published = context.update ? context.update->publishedRendererState : render->publishedRendererState;
            if (published) context.materials = published->materials.payload.Get<PublishedMaterialState>();
            context.published = published.get();
            return context;
        }

        // The CLod fetch's constants a pixel's bin or resolve reads: the visible clusters and, when the graph has them, the
        // Reyes dice queue and the palette side band.
        struct ClusterViews {
            std::shared_ptr<org::GloballyIndexedResource> visibleClusters, diceQueue, sideBand;
            uint32_t patchIndexBase = 0;
        };

        void DeclareClusterConstants(org::PassBuilder& builder, const ClusterViews& views, HostBindings& out) {
            out.constants.push_back(ViewConstant(VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX, builder.ShaderResource(views.visibleClusters)));
            out.constants.push_back(views.diceQueue
                ? ViewConstant(VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX, builder.ShaderResource(views.diceQueue))
                : ValueConstant(VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX, UINT32_MAX));
            out.constants.push_back(ValueConstant(VISBUF_REYES_PATCH_INDEX_BASE, views.patchIndexBase));
            out.constants.push_back(views.sideBand
                ? ViewConstant(VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX, builder.ShaderResource(views.sideBand))
                : ValueConstant(VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX, UINT32_MAX));
        }

        // Histogram and pixel list: the visibility buffer and the rows a cluster's material slot resolves through.
        HostBindings DeclareClassify(org::PassBuilder& builder, const ClusterViews& views) {
            HostBindings bindings;
            DeclareClusterConstants(builder, views, bindings);
            builder.ShaderResource(Builtin::PrimaryCamera::VisibilityTexture, Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer,
                Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases, Builtin::PerMaterialDataBuffer);
            // A material bound to a compiled program is listed under the program's bin (BrMaterialPrograms.h: the row records).
            builder.ShaderResource(program_res::RowRecords);
            builder.ConstantBuffer(Builtin::PerFrameBuffer);
            return bindings;
        }

        // What the program host and CLod's fetch read in both evaluations (pixels and ray hits): CLod's pages and frame, the
        // geometry and skinning, the material rows and texture streaming, the program tables and their footprint feedback, the
        // debug target and the provider resource sets of the programs (BrProviderResources.h; OP8.2: the terrain module's sampling
        // where a terrain program is held), with `extraSets` (the compose pass's overlay sources').
        void DeclareProgramHostReads(org::PassBuilder& builder, const std::shared_ptr<org::ResourceGroup>& clodSlabs, bool terrainRvtEnabled,
            HostBindings& bindings, std::span<const std::string> extraSets = {}) {
            if (clodSlabs) builder.ShaderResource(ResourceGroupResolver(clodSlabs));
            builder.ConstantBuffer(kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
            builder.ShaderResource(Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer,
                Builtin::PerObjectBuffer, Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases, Builtin::CameraBuffer,
                Builtin::NormalMatrixBuffer, Builtin::SkeletonResources::InverseBindMatrices, Builtin::SkeletonResources::BoneTransforms,
                Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::PerMaterialDataBuffer, Builtin::Material::TextureStreamingMetadataBuffer,
                Builtin::CLod::GroupChunks, Builtin::CLod::Groups, Builtin::CLod::GroupPageMap, Builtin::CLod::MeshMetadata,
                Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
                Builtin::SkeletonResources::InverseSkinMatrices);
            // Compiled programs: the program host interface (BrProgramHostInterface.h: the row records, the program tables and
            // the footprint feedback, which texture streaming's requests come from; materials seen in reflections ask for their
            // mips like any others).
            org::modules::ShaderInterfaceDeclarer(builder).Declare(&BrProgramHostInterface());
            builder.UnorderedAccess(Builtin::DebugVisualization, Builtin::Material::TextureStreamingFeedbackBuffer);
            builder.ConstantBuffer(Builtin::PerFrameBuffer);
            // What the programs' providers read (the terrain program's: the terrain module's frame, material rows and, with the RVT,
            // its pages and requests). Without the RVT the programs still name the Terrain::Rvt* slots; they bind as absent.
            DeclareBrProviderResources(builder, extraSets);
            if (!terrainRvtEnabled) bindings.absentPrefixes = kRvtPrefixes;
        }

        // Evaluation: everything CLod's resolve and the material code read (DeclareProgramHostReads), with the visibility
        // buffer and the Reyes resolve's tables.
        HostBindings DeclareEvaluate(org::PassBuilder& builder, const MaterialEvaluationBuildInputs& inputs, bool terrainRvtEnabled,
            std::span<const std::string> extraSets = {}) {
            HostBindings bindings;
            bindings.constants.push_back(ViewConstant(VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX, builder.ShaderResource(inputs.visibleClusters)));
            bindings.constants.push_back(ViewConstant(VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX,
                builder.ShaderResource(inputs.visibleClusterTransformIndices)));
            bindings.constants.push_back(inputs.reyesDiceQueue
                ? ViewConstant(VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX, builder.ShaderResource(inputs.reyesDiceQueue))
                : ValueConstant(VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX, UINT32_MAX));
            const uint32_t patchIndexBase = CLodReyesPatchVisibilityIndexBase(inputs.visibleClusterCapacity);
            bindings.constants.push_back(ValueConstant(VISBUF_REYES_PATCH_INDEX_BASE, patchIndexBase));
            const bool tessTables = inputs.reyesTessTableConfigs && inputs.reyesTessTableVertices && inputs.reyesTessTableTriangles;
            if (tessTables) {
                bindings.constants.push_back(ViewConstant(VISBUF_REYES_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX, builder.ShaderResource(inputs.reyesTessTableConfigs)));
                bindings.constants.push_back(ViewConstant(VISBUF_REYES_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX, builder.ShaderResource(inputs.reyesTessTableVertices)));
                bindings.constants.push_back(ViewConstant(VISBUF_REYES_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX, builder.ShaderResource(inputs.reyesTessTableTriangles)));
            } else {
                for (const uint32_t index : { VISBUF_REYES_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX, VISBUF_REYES_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX,
                         VISBUF_REYES_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX })
                    bindings.constants.push_back(ValueConstant(index, UINT32_MAX));
            }
            // The fetch (materials_program_pixel.hlsli) only decodes a visibility entry as a Reyes patch when the dice queue is bound and the entry's
            // index is at or above the base. Without the dice queue, a patch entry is read as an ordinary visible cluster past
            // the end of that table, so geometry the patch rasterizer wrote is never shaded, and neither condition reports
            // itself: log the wiring once per declaration (the first few).
            static std::atomic<std::uint32_t> logged{ 0 };
            if (logged.fetch_add(1, std::memory_order_relaxed) < 8u) {
                spdlog::info("EvaluateMaterialGroups Reyes resolve bindings: diceQueue={} tessTables={} patchIndexBase={} visibleClusterCapacity={}",
                    inputs.reyesDiceQueue != nullptr, tessTables, patchIndexBase, inputs.visibleClusterCapacity);
            }
            builder.ShaderResource(Builtin::PrimaryCamera::VisibilityTexture);
            // Written (OP7.6b, R5's CS-1): a depth-pushed row's pixels get their true depth back (materials_program_pixel.hlsli
            // BrResolvePushedDepth), after CLod's last depth copy; a composed pixel lit at its source gets the source's depth
            // (materials_compose.hlsli MaterialsHostComposeLitAt). Nothing here reads it.
            builder.UnorderedAccess(Builtin::PrimaryCamera::LinearDepthMap);
            DeclareProgramHostReads(builder, inputs.clodSlabResources, terrainRvtEnabled, bindings, extraSets);
            return bindings;
        }

        bool MakeFrame(const org::IHostExecutionData* hostData, Stage stage, Frame& frame) {
            const FrameContext context = ContextOf(hostData);
            if (!context.present) return false;
            const auto* update = context.update;
            const auto* materials = context.materials.get();
            const auto resolution = context.resolution;
            switch (stage) {
            case Stage::Histogram:
            case Stage::PixelList: {
                // Voxel content without a live program lists under the fixed voxel fallback bin (MaterialBinKeys.h).
                const uint32_t voxelBin = kMaterialBinVoxelFallback;
                frame.width = resolution.x;
                frame.height = resolution.y;
                frame.constants.emplace_back(VISBUF_VOXEL_MATERIAL_BIN_INDEX, voxelBin);
                // The binding table's entries in the version this frame binds (its publication's program storage).
                frame.constants.emplace_back(MATERIALS_HOST_PROGRAM_BINDING_ROWS, BrMaterialProgramBindingRows(context.published));
                return true;
            }
            case Stage::Compose:
            case Stage::ComposeForm:
                // The overlay sources composed over the stored surface (OP7.6), over the compose lists: the render extent, and the
                // fetch's constants a Field source's query reads.
                frame.width = resolution.x;
                frame.height = resolution.y;
                frame.constants.emplace_back(VISBUF_REYES_USE_NORMAL_MAPS, CLodReyesUseNormalMaps() ? 1u : 0u);
                frame.constants.emplace_back(VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT, std::bit_cast<uint32_t>(CLodReyesObjectNormalMapBlend()));
                return true;
            case Stage::Evaluate: {
                // Evaluation takes its programs from an update's publication only.
                if (!update || !materials) return false;
                VisitMaterialEvaluationPrograms(*materials, update->outputType,
                    [&](MaterialBinKey, MaterialBinKey shaderKey, uint32_t slot) {
                        // Test switch (it measures what empty steps cost): steps of bins empty at the last pixel count readback are left out. Not safe: a bin
                        // that gains pixels before the next readback is not evaluated.
                        static const bool skipEmpty = [] {
                            char* value = nullptr;
                            size_t length = 0;
                            const bool set = _dupenv_s(&value, &length, "BR_TEST_SKIP_EMPTY_BINS") == 0 && value != nullptr && value[0] == '1';
                            free(value);
                            return set;
                        }();
                        if (skipEmpty && BrMaterialBinWasEmpty(slot)) return;
                        frame.programs.push_back({ shaderKey, slot });
                    });
                {
                    // The step count (one pipeline and one indirect dispatch each; an empty bin's has a command count of 0 since OP6.5), on change.
                    static std::atomic<uint64_t> logged{ ~0ull };
                    const uint64_t key = frame.programs.size();
                    if (logged.exchange(key, std::memory_order_relaxed) != key)
                        spdlog::info("Material evaluation: {} steps (program bins)", frame.programs.size());
                }
                if (frame.programs.empty()) return true;
                frame.constants.emplace_back(VISBUF_REYES_USE_NORMAL_MAPS, CLodReyesUseNormalMaps() ? 1u : 0u);
                frame.constants.emplace_back(MATERIALS_HOST_REYES_TERRAIN_NORMAL_BLEND_AS_UINT, std::bit_cast<uint32_t>(BrTerrainReyesNormalBlend()));
                frame.constants.emplace_back(MATERIALS_HOST_REYES_TERRAIN_NORMAL_MIP_BIAS, BrTerrainReyesNormalMipBias());
                frame.constants.emplace_back(VISBUF_REYES_OBJECT_NORMAL_MAP_BLEND_AS_UINT, std::bit_cast<uint32_t>(CLodReyesObjectNormalMapBlend()));
                return true;
            }
            default:
                frame.bins = materials ? materials->binsUsed : 0u;
                return true;
            }
        }

        // The hit classification (stage 7). Histogram and pixel list: the hits and the rows' ray hit bins.
        HostBindings DeclareHitClassify(org::PassBuilder& builder, const std::shared_ptr<org::Buffer>& hits) {
            HostBindings bindings;
            bindings.constants.push_back(ViewConstant(MATERIALS_HOST_RAY_HITS_BUFFER, builder.ShaderResource(hits)));
            builder.ShaderResource(program_res::RowRecords);
            builder.ConstantBuffer(Builtin::PerFrameBuffer);
            return bindings;
        }

        // Evaluation of hits: the hit, CLod's fetch from the hit's cluster (no visible cluster buffer, no Reyes), and what the
        // program host reads (DeclareProgramHostReads).
        HostBindings DeclareHitEvaluate(org::PassBuilder& builder, const std::shared_ptr<org::ResourceGroup>& clodSlabs,
            const std::shared_ptr<org::Buffer>& hits, bool terrainRvtEnabled) {
            HostBindings bindings;
            bindings.constants.push_back(ViewConstant(MATERIALS_HOST_RAY_HITS_BUFFER, builder.ShaderResource(hits)));
            for (const uint32_t index : { VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX, VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX,
                     VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX, VISBUF_REYES_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX,
                     VISBUF_REYES_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX, VISBUF_REYES_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX })
                bindings.constants.push_back(ValueConstant(index, UINT32_MAX));
            bindings.constants.push_back(ValueConstant(VISBUF_REYES_PATCH_INDEX_BASE, UINT32_MAX));
            DeclareProgramHostReads(builder, clodSlabs, terrainRvtEnabled, bindings);
            return bindings;
        }

        bool MakeHitFrame(const org::IHostExecutionData* hostData, Stage stage, Frame& frame) {
            const FrameContext context = ContextOf(hostData);
            if (!context.present) return false;
            const auto* materials = context.materials.get();
            switch (stage) {
            case Stage::Histogram:
            case Stage::PixelList:
                frame.width = context.resolution.x;
                frame.height = context.resolution.y;
                return true;
            case Stage::Evaluate:
                // Every program bin's ray hit variant; the pass skips one not built yet, and no hit lists under it until it is
                // (RayHitBins goes live with the variant).
                if (!context.update || !materials) return false;
                // The bin keys, without the pixel evaluation's debug dimensions (a ray hit writes no debug view).
                VisitMaterialEvaluationPrograms(*materials, OutputType::COLOR,
                    [&](MaterialBinKey binKey, MaterialBinKey, uint32_t slot) {
                        if (!IsMaterialProgramBinKey(binKey) || (binKey & (kMaterialProgramReyesPatchGeometry | kMaterialProgramVoxelGeometry)) != 0u) return;
                        frame.programs.push_back({ MaterialProgramShaderKey(binKey) | kMaterialProgramRayHitGeometry, slot });
                    });
                return true;
            default:
                frame.bins = materials ? materials->binsUsed : 0u;
                return true;
            }
        }
    } // namespace

    std::shared_ptr<::materials::Module> CreateBrMaterialsModule() {
        // Test switch (D193 (b)): BR_TEST_NO_RUNTIME_GATES=1 generates programs without runtime gates (their files have their own
        // keys), for the A/B against the gated code on one build. Programs a preprocess generated keep their gates.
        {
            char* value = nullptr;
            size_t length = 0;
            if (_dupenv_s(&value, &length, "BR_TEST_NO_RUNTIME_GATES") == 0 && value != nullptr && value[0] == '1') slab::mg::SetRuntimeGates(false);
            free(value);
        }
        ::materials::ModuleOptions options;
        options.classifications = { std::string(kBrMaterialsMainClassification), std::string(kBrMaterialsHitClassification) };
        if (const uint64_t forced = BrMaterialTableMinCapacity(); forced != 0u)
        {
            options.initialBins = static_cast<uint32_t>(std::min<uint64_t>(forced, ::materials::evaluation::kMaxBins));
            options.minimumTableCapacity = forced;
        }
        options.surfaceRecordStride = kBrSurfaceRecordStride;
        return ::materials::Module::Create(&ModuleHost(), std::move(options));
    }

    org::ModuleBindings MakeBrMaterialsBindings() {
        org::ModuleBindings bindings;
        for (const ::materials::surface::Target& target : ::materials::surface::Targets()) {
            if (!::materials::surface::IsFrameTarget(target)) continue;
            const std::string_view host = BrSurfaceHostName(target.exportPlane);
            bindings.resources[::materials::surface::ExportName(kBrMaterialsMainClassification, true, target)] = std::string(host);
            bindings.resources[::materials::surface::ExportName(kBrMaterialsHitClassification, false, target)] = BrRayHitResourceName(host);
        }
        // The classification buffers: the primary's by the module's names (no binding), the hit classification's exports by the
        // names the hit passes declare for them (MakeBrMaterialHitEvaluationOptions' resourceName).
        const auto bindHit = [&bindings](std::string_view name) {
            const std::string hitExport = ::materials::ClassificationExportName(kBrMaterialsHitClassification, false, name);
            bindings.resources[hitExport] = BrRayHitResourceName(hitExport);
        };
        for (uint32_t buffer = 0; buffer < uint32_t(::materials::BinBuffer::Count); ++buffer) bindHit(::materials::BinBufferName(::materials::BinBuffer(buffer)));
        for (const std::string_view name : { ::materials::evaluation::res::PixelList, ::materials::evaluation::res::TotalPixelCount }) bindHit(name);
        // The record pool and its cursor (shared by both classifications), by the names the passes and the lighting declare. The
        // program storage keeps the module's names.
        bindings.resources[::materials::ProgramBufferExportName(::materials::ProgramBuffer::RecordPool)] = std::string(Builtin::Surface::RecordPool);
        bindings.resources[::materials::ProgramBufferExportName(::materials::ProgramBuffer::RecordCursor)] = std::string(Builtin::Surface::RecordCursor);
        return bindings;
    }

    std::string BrRayHitResourceName(std::string_view moduleName) {
        // The hit classification's own surface export (Materials::RayHits::Surface::<plane>, which its evaluation passes declare)
        // by the primary plane's host name, as MakeBrMaterialsBindings binds it.
        const std::string hitSurface = "Materials::" + std::string(kBrMaterialsHitClassification) + "::Surface::";
        if (moduleName.starts_with(hitSurface)) return "br.reflection-hits/" + std::string(BrSurfaceHostName(moduleName.substr(hitSurface.size())));
        // The hit classification's own buffer exports (Materials::RayHits::Evaluation::<leaf>, which its passes declare) by the
        // primary buffer's name.
        const std::string hitEvaluation = "Materials::" + std::string(kBrMaterialsHitClassification) + "::Evaluation::";
        if (moduleName.starts_with(hitEvaluation))
            return "br.reflection-hits/Materials::Evaluation::" + std::string(moduleName.substr(hitEvaluation.size()));
        // A primary surface export by its host name first (BrSurfaceResourceName).
        const std::string name = BrSurfaceResourceName(moduleName);
        // Shared with the primary classification: the pool and cursor its records follow, and the per-bin record words.
        if (name == Builtin::Surface::RecordPool || name == Builtin::Surface::RecordCursor || name == ::materials::evaluation::res::BinRecordWords)
            return name;
        return "br.reflection-hits/" + name;
    }

    materials::evaluation::Options MakeBrMaterialHitEvaluationOptions(std::shared_ptr<org::ResourceGroup> clodSlabs,
        std::shared_ptr<org::Buffer> hits, bool terrainRvtEnabled) {
        if (!hits) throw std::invalid_argument("materials::evaluation: the hit classification needs the hit buffer");
        materials::evaluation::Options options;
        options.host = &ModuleHost();
        options.shaderDirectory = BrModuleShaderDirectory(materials::kShaderPrefix);
        options.declare = [clodSlabs, hits, terrainRvtEnabled](org::PassBuilder& builder, Stage stage) -> HostBindings {
            switch (stage) {
            case Stage::Histogram:
            case Stage::PixelList: return DeclareHitClassify(builder, hits);
            case Stage::Evaluate: return DeclareHitEvaluate(builder, clodSlabs, hits, terrainRvtEnabled);
            case Stage::Reset:
            case Stage::Commands: builder.ConstantBuffer(Builtin::PerFrameBuffer); return {};
            default: return {};
            }
        };
        options.frame = [](const org::IHostExecutionData* hostData, Stage stage, Frame& frame) { return MakeHitFrame(hostData, stage, frame); };
        options.programDefines = [](uint64_t key) { return BrMaterialEvaluationProgramDefines(key); };
        options.classification = std::string(kBrMaterialsHitClassification);
        options.resourceName = [](std::string_view name) { return BrRayHitResourceName(name); };
        options.classifyDefines = { { L"MATERIALS_HOST_RAY_HITS", L"1" } };
        options.label = ".RayHits";
        options.appendRecords = true;
        return options;
    }

    void VisitMaterialEvaluationPrograms(const PublishedMaterialState& materials, uint32_t outputType,
        const std::function<void(MaterialBinKey, MaterialBinKey, uint32_t)>& consume) {
        for (std::size_t index = 0; index < materials.activeBinKeys.size(); ++index) {
            const MaterialBinKey binKey = materials.activeBinKeys[index];
            if (index >= materials.activeBins.size()) continue;
            const uint32_t slot = materials.activeBins[index];
            if (slot >= materials.binsUsed) continue;
            // Every evaluated bin is a compiled program's (terrain's too, OP7.2). A program with a host debug node (the
            // terrain's) adds the evaluation's debug dimensions: its debug views under a debug output type, the RVT telemetry
            // under its debug switch.
            if (!IsMaterialProgramBinKey(binKey)) continue;
            // A gate variant bin (D193 (b)) runs its program's pipeline.
            MaterialBinKey key = MaterialProgramShaderKey(binKey);
            if (BrMaterialProgramHasHostEvaluationDebug(binKey)) {
                if (outputType != OutputType::COLOR) key |= kMaterialProgramHostDebugViews;
                if (IsTerrainRvtTelemetryDebugEnabled()) key |= kMaterialProgramHostRvtTelemetry;
            }
            consume(binKey, key, slot);
        }
    }

    std::vector<org::modules::PipelineShaderDefine> BrMaterialEvaluationProgramDefines(MaterialBinKey shaderKey) {
        // The fetch's defines only (OP5c.4). The renderer's base lighting defines (PSOManager::GetShaderDefines) are for
        // deferred.hlsl and lighting.hlsli, which the evaluation kernel does not include; they only keyed the bins on renderer state.
        // A compiled program's bin: the program's defines (materials::evaluation::ProgramBinDefines).
        if (!IsMaterialProgramBinKey(shaderKey)) {
            spdlog::error("Material evaluation: key {:#x} is not a program bin's; only programs evaluate", shaderKey);
            return {};
        }
        std::vector<org::modules::PipelineShaderDefine> defines =
            BrMaterialProgramDefines(shaderKey & ~(kMaterialProgramHostDebugViews | kMaterialProgramHostRvtTelemetry));
        // The evaluation's debug dimensions (VisitMaterialEvaluationPrograms): the host node's debug views
        // (TerrainHost/terrain_material_nodes.hlsli), and its samplers counting into the RVT's stats (terrain.hlsli
        // TERRAIN_RVT_TELEMETRY). The preprocess compiles both, alone and together (ShaderArtifactCompilation.cpp, OP7.4).
        // The debug views include the materials module's provider defaults view (materialProgramEvaluation.hlsli).
        if ((shaderKey & kMaterialProgramHostDebugViews) != 0u) {
            defines.push_back({ L"BR_MATERIALS_HOST_DEBUG_VIEWS", L"1" });
            defines.push_back({ L"MATERIALS_PROGRAM_DEFAULTS_VIEW", L"1" });
        }
        if ((shaderKey & kMaterialProgramHostRvtTelemetry) != 0u) defines.push_back({ L"TERRAIN_RVT_TELEMETRY", L"1" });
        return defines;
    }

    materials::evaluation::Options MakeBrMaterialEvaluationOptions(const MaterialEvaluationBuildInputs& inputs, bool terrainRvtEnabled) {
        if (!inputs.IsValid()) throw std::invalid_argument("materials::evaluation needs captured build inputs");
        materials::evaluation::Options options;
        options.host = &ModuleHost();
        options.shaderDirectory = BrModuleShaderDirectory(materials::kShaderPrefix);
        const ClusterViews views{ inputs.visibleClusters, inputs.reyesDiceQueue, inputs.visibleClusterTransformIndices,
            CLodReyesPatchVisibilityIndexBase(inputs.visibleClusterCapacity) };
        // The compose stages (OP7.6): their pipelines over every registered overlay source, built while one is registered; an
        // object opting in or out changes neither.
        options.fieldDefines = BrMaterialComposeFieldDefines();
        options.compose = !options.fieldDefines.empty();
        options.declare = [inputs, views, terrainRvtEnabled](org::PassBuilder& builder, Stage stage) -> HostBindings {
            switch (stage) {
            case Stage::Histogram:
            case Stage::PixelList: return DeclareClassify(builder, views);
            case Stage::Evaluate: return DeclareEvaluate(builder, inputs, terrainRvtEnabled);
            case Stage::Compose:
            case Stage::ComposeForm: {
                // A Field source's pixels fetch as a bin's (materials_compose.hlsli), and its functions read its own resource sets.
                std::vector<std::string> sourceSets;
                for (const auto& source : MaterialOverlaySources()->Sources())
                    sourceSets.insert(sourceSets.end(), source.resources.begin(), source.resources.end());
                return DeclareEvaluate(builder, inputs, terrainRvtEnabled, sourceSets);
            }
            case Stage::Reset:
            case Stage::Commands: builder.ConstantBuffer(Builtin::PerFrameBuffer); return {};
            default: return {};
            }
        };
        options.frame = [](const org::IHostExecutionData* hostData, Stage stage, Frame& frame) { return MakeFrame(hostData, stage, frame); };
        options.programDefines = [](uint64_t key) { return BrMaterialEvaluationProgramDefines(key); };
        // The surface planes by BasicRenderer's names (the module declares its exports' names).
        options.resourceName = [](std::string_view name) { return BrSurfaceResourceName(name); };
        return options;
    }

    org::modules::ModulePipeline RequestBrMaterialEvaluationProgram(MaterialBinKey shaderKey) {
        materials::evaluation::Options options;
        options.host = &ModuleHost();
        options.programDefines = [](uint64_t key) { return BrMaterialEvaluationProgramDefines(key); };
        return materials::evaluation::SharedProgramCache(options)->Request(shaderKey);
    }
} // namespace br::render
