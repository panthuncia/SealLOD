#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"

#include <array>
#include <atomic>
#include <bit>
#include <memory>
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

#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"
#include "Integrations/BrModuleShaderRoots.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/Materials/BrSurfaceNames.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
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
        // debug target and the terrain module's sampling.
        void DeclareProgramHostReads(org::PassBuilder& builder, const std::shared_ptr<org::ResourceGroup>& clodSlabs, bool terrainRvtEnabled,
            HostBindings& bindings) {
            if (clodSlabs) builder.ShaderResource(ResourceGroupResolver(clodSlabs));
            builder.ConstantBuffer(kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
            builder.ShaderResource(Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer,
                Builtin::PerObjectBuffer, Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases, Builtin::CameraBuffer,
                Builtin::NormalMatrixBuffer, Builtin::SkeletonResources::InverseBindMatrices, Builtin::SkeletonResources::BoneTransforms,
                Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::PerMaterialDataBuffer, Builtin::Material::TextureStreamingMetadataBuffer,
                Builtin::CLod::GroupChunks, Builtin::CLod::Groups, Builtin::CLod::GroupPageMap, Builtin::CLod::MeshMetadata,
                Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
                Builtin::SkeletonResources::InverseSkinMatrices);
            // Compiled programs (materials_program_host.hlsli, materials_program_pixel.hlsli, materials_program_binding.hlsli).
            builder.ShaderResource(program_res::RowRecords, program_res::Rows, program_res::Constants, program_res::Spans,
                program_res::DynamicOffsets, program_res::Dynamic, program_res::InstanceRecords);
            // Their footprint feedback (materialFootprint.hlsli), which texture streaming's requests come from; materials seen in
            // reflections ask for their mips like any others.
            builder.UnorderedAccess(program_res::Footprints);
            builder.UnorderedAccess(Builtin::DebugVisualization, Builtin::Material::TextureStreamingFeedbackBuffer);
            builder.ConstantBuffer(Builtin::PerFrameBuffer);
            // The terrain module's frame, the material rows and, with the RVT, its pages and requests. Without the RVT the
            // programs still name the Terrain::Rvt* slots; they bind as absent.
            DeclareBrTerrainSampling(builder, terrainRvtEnabled);
            if (!terrainRvtEnabled) bindings.absentPrefixes = kRvtPrefixes;
        }

        // Evaluation: everything CLod's resolve and the material code read (DeclareProgramHostReads), with the visibility
        // buffer and the Reyes resolve's tables.
        HostBindings DeclareEvaluate(org::PassBuilder& builder, const MaterialEvaluationBuildInputs& inputs, bool terrainRvtEnabled) {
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
            // clodResolveCommon.hlsli only decodes a visibility entry as a Reyes patch when the dice queue is bound and the entry's
            // index is at or above the base. Without the dice queue, a patch entry is read as an ordinary visible cluster past
            // the end of that table, so geometry the patch rasterizer wrote is never shaded, and neither condition reports
            // itself: log the wiring once per declaration (the first few).
            static std::atomic<std::uint32_t> logged{ 0 };
            if (logged.fetch_add(1, std::memory_order_relaxed) < 8u) {
                spdlog::info("EvaluateMaterialGroups Reyes resolve bindings: diceQueue={} tessTables={} patchIndexBase={} visibleClusterCapacity={}",
                    inputs.reyesDiceQueue != nullptr, tessTables, patchIndexBase, inputs.visibleClusterCapacity);
            }
            builder.ShaderResource(Builtin::PrimaryCamera::VisibilityTexture, Builtin::PrimaryCamera::LinearDepthMap);
            DeclareProgramHostReads(builder, inputs.clodSlabResources, terrainRvtEnabled, bindings);
            return bindings;
        }

        // terrainRegion: the graph this pass belongs to has the terrain region passes, which evaluate terrain instead. It is the
        // graph's, not the setting's: the setting changes at once, while the graph that has (or lacks) the region passes
        // replaces this one only when its build attaches. Until then this graph evaluates terrain as before (stage 3d3).
        bool MakeFrame(const org::IHostExecutionData* hostData, Stage stage, Frame& frame, bool terrainRegion) {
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
            case Stage::Evaluate: {
                // Evaluation takes its programs from an update's publication only.
                if (!update || !materials) return false;
                VisitMaterialEvaluationPrograms(*materials, terrainRegion, update->outputType,
                    [&](MaterialBinKey, MaterialBinKey shaderKey, uint32_t slot) {
                        // Test switch (P1): steps of bins empty at the last pixel count readback are left out. Not safe: a bin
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
                    // The step count (one pipeline and one indirect dispatch each, empty or not; Materials_Cutover.md P1), on change.
                    static std::atomic<uint64_t> logged{ ~0ull };
                    uint32_t programBins = 0;
                    for (const auto& program : frame.programs) programBins += IsMaterialProgramBinKey(program.key) ? 1u : 0u;
                    const uint64_t key = (uint64_t{ programBins } << 32) | frame.programs.size();
                    if (logged.exchange(key, std::memory_order_relaxed) != key)
                        spdlog::info("Material evaluation: {} steps ({} program bins, {} terrain bins)", frame.programs.size(),
                            programBins, frame.programs.size() - programBins);
                }
                if (frame.programs.empty()) return true;
                frame.constants.emplace_back(VISBUF_REYES_USE_NORMAL_MAPS, CLodReyesUseNormalMaps() ? 1u : 0u);
                frame.constants.emplace_back(VISBUF_REYES_TERRAIN_NORMAL_BLEND_AS_UINT, std::bit_cast<uint32_t>(CLodReyesTerrainNormalBlend()));
                frame.constants.emplace_back(VISBUF_REYES_TERRAIN_NORMAL_MIP_BIAS, CLodReyesTerrainNormalMipBias());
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
                VisitMaterialEvaluationPrograms(*materials, false, context.update->outputType,
                    [&](MaterialBinKey, MaterialBinKey key, uint32_t slot) {
                        if (!IsMaterialProgramBinKey(key) || (key & (kMaterialProgramReyesPatchGeometry | kMaterialProgramVoxelGeometry)) != 0u) return;
                        frame.programs.push_back({ key | kMaterialProgramRayHitGeometry, slot });
                    });
                return true;
            default:
                frame.bins = materials ? materials->binsUsed : 0u;
                return true;
            }
        }
    } // namespace

    std::shared_ptr<::materials::Module> CreateBrMaterialsModule() {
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
        // The classification buffers: the primary's by the module's names (no binding), the hit classification's by the names the
        // hit passes declare (MakeBrMaterialHitEvaluationOptions' resourceName).
        for (uint32_t buffer = 0; buffer < uint32_t(::materials::BinBuffer::Count); ++buffer) {
            const auto name = ::materials::BinBufferName(::materials::BinBuffer(buffer));
            bindings.resources[::materials::ClassificationExportName(kBrMaterialsHitClassification, false, name)] = BrRayHitResourceName(name);
        }
        for (const std::string_view name : { ::materials::evaluation::res::PixelList, ::materials::evaluation::res::TotalPixelCount })
            bindings.resources[::materials::ClassificationExportName(kBrMaterialsHitClassification, false, name)] = BrRayHitResourceName(name);
        // The record pool and its cursor (shared by both classifications), by the names the passes and the lighting declare. The
        // program storage keeps the module's names.
        bindings.resources[::materials::ProgramBufferExportName(::materials::ProgramBuffer::RecordPool)] = std::string(Builtin::Surface::RecordPool);
        bindings.resources[::materials::ProgramBufferExportName(::materials::ProgramBuffer::RecordCursor)] = std::string(Builtin::Surface::RecordCursor);
        return bindings;
    }

    std::string BrRayHitResourceName(std::string_view moduleName) {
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
        options.resourceName = [](std::string_view name) { return BrRayHitResourceName(name); };
        options.classifyDefines = { { L"MATERIALS_HOST_RAY_HITS", L"1" } };
        options.label = ".RayHits";
        options.appendRecords = true;
        return options;
    }

    void VisitMaterialEvaluationPrograms(const PublishedMaterialState& materials, bool terrainEvaluation, uint32_t outputType,
        const std::function<void(MaterialBinKey, MaterialBinKey, uint32_t)>& consume) {
        for (std::size_t index = 0; index < materials.activeBinKeys.size(); ++index) {
            const MaterialBinKey binKey = materials.activeBinKeys[index];
            if (index >= materials.activeBins.size()) continue;
            const uint32_t slot = materials.activeBins[index];
            if (slot >= materials.binsUsed) continue;
            // A compiled program's bin is its own key (BrMaterialPrograms.h): no dimensions to fold.
            if (IsMaterialProgramBinKey(binKey)) {
                consume(binKey, binKey, slot);
                continue;
            }
            // Terrain's two bins (stage 14f), unless the terrain region passes shade them; the evaluation dimensions are the
            // renderer's (the colour output, the RVT telemetry debug switch).
            if (!IsMaterialTerrainBinKey(binKey) || terrainEvaluation) continue;
            MaterialBinKey key = binKey;
            if (outputType == OutputType::COLOR) key |= kMaterialEvalColorOnly;
            if (IsTerrainRvtTelemetryDebugEnabled()) key |= kMaterialEvalTerrainRvtTelemetry;
            consume(binKey, key, slot);
        }
    }

    std::vector<org::modules::PipelineShaderDefine> BrMaterialEvaluationProgramDefines(MaterialBinKey shaderKey) {
        // The fetch's defines only (OP5c.4). The renderer's base lighting defines (PSOManager::GetShaderDefines) are for
        // deferred.hlsl and lighting.hlsli, which the evaluation kernel does not include; they only keyed the bins on renderer state.
        // A compiled program's bin: the program's defines (materials::evaluation::ProgramBinDefines).
        if (IsMaterialProgramBinKey(shaderKey)) return BrMaterialProgramDefines(shaderKey);
        std::vector<org::modules::PipelineShaderDefine> defines;
        // A terrain key: the terrain resolve (clodResolveCommon.hlsli) in its configuration.
        defines.push_back({ L"PSO_TERRAIN", L"1" });
        if ((shaderKey & kMaterialProgramReyesPatchGeometry) != 0u) defines.push_back({ L"PSO_CLOD_REYES_PATCH", L"1" });
        if ((shaderKey & kMaterialEvalColorOnly) != 0u) defines.push_back({ L"VISUTIL_COLOR_ONLY_GBUFFER_EVAL", L"1" });
        if ((shaderKey & kMaterialEvalTerrainRvtTelemetry) != 0u) defines.push_back({ L"TERRAIN_RVT_TELEMETRY", L"1" });
        defines.push_back({ L"VISUTIL_SPECIALIZED_MATERIAL_EVAL", L"1" });
        defines.push_back({ L"VISUTIL_USE_CACHED_VIS_KEY", L"1" });
        defines.push_back({ L"MATERIAL_EVAL_COMPILED_UV_REQUIREMENTS", L"1" });
        defines.push_back({ L"VSM_RECEIVER_SCREEN_TRACE", L"1" });
        return defines;
    }

    materials::evaluation::Options MakeBrMaterialEvaluationOptions(const MaterialEvaluationBuildInputs& inputs, bool terrainRvtEnabled,
        bool terrainRegionInGraph) {
        if (!inputs.IsValid()) throw std::invalid_argument("materials::evaluation needs captured build inputs");
        materials::evaluation::Options options;
        options.host = &ModuleHost();
        options.shaderDirectory = BrModuleShaderDirectory(materials::kShaderPrefix);
        const ClusterViews views{ inputs.visibleClusters, inputs.reyesDiceQueue, inputs.visibleClusterTransformIndices,
            CLodReyesPatchVisibilityIndexBase(inputs.visibleClusterCapacity) };
        options.declare = [inputs, views, terrainRvtEnabled](org::PassBuilder& builder, Stage stage) -> HostBindings {
            switch (stage) {
            case Stage::Histogram:
            case Stage::PixelList: return DeclareClassify(builder, views);
            case Stage::Evaluate: return DeclareEvaluate(builder, inputs, terrainRvtEnabled);
            case Stage::Reset:
            case Stage::Commands: builder.ConstantBuffer(Builtin::PerFrameBuffer); return {};
            default: return {};
            }
        };
        options.frame = [terrainRegionInGraph](const org::IHostExecutionData* hostData, Stage stage, Frame& frame) {
            return MakeFrame(hostData, stage, frame, terrainRegionInGraph);
        };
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
