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
#include <BasicRenderer/Extensions/IndirectCommand.h>
#include <BasicRenderer/Pipeline/MaterialEvalVariants.h>
#include <Materials/Materials.h>
#include <Materials/SurfaceContract.h>

#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "BuiltinResources.h"
#include "Integrations/BrModuleShaderRoots.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Integrations/Materials/Evaluation/RenderPasses/ResolveMaterialTextureDescriptorsPass.h"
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
            // A material bound to a compiled program is listed under the program's bin (BrMaterialPrograms.h).
            builder.ShaderResource(program_res::Bindings);
            builder.ConstantBuffer(Builtin::PerFrameBuffer);
            return bindings;
        }

        // Evaluation: everything CLod's resolve and the material code read, the debug target, texture streaming's feedback and
        // the terrain module's sampling.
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
            if (inputs.clodSlabResources) builder.ShaderResource(ResourceGroupResolver(inputs.clodSlabResources));
            builder.ConstantBuffer(kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
            builder.ShaderResource(Builtin::PrimaryCamera::VisibilityTexture, Builtin::PrimaryCamera::LinearDepthMap, Builtin::PerMeshInstanceBuffer,
                Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer, Builtin::PerObjectBuffer, Builtin::PerMeshBuffer,
                Builtin::CLod::AssemblyMaterialBases, Builtin::CameraBuffer, Builtin::NormalMatrixBuffer,
                Builtin::SkeletonResources::InverseBindMatrices, Builtin::SkeletonResources::BoneTransforms,
                Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::PerMaterialDataBuffer, "Builtin::PerMaterialEvalDataBuffer",
                Builtin::Material::TextureStreamingMetadataBuffer,
                kMaterialResolvedTextureDescriptorsResource, // ResolveMaterialTextureDescriptorsPass
                Builtin::CLod::GroupChunks, Builtin::CLod::Groups, Builtin::CLod::GroupPageMap, Builtin::CLod::MeshMetadata,
                Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
                Builtin::SkeletonResources::InverseSkinMatrices, Builtin::PerMaterialOpenPBRDataBuffer, ::materials::res::Rows::Slab,
                ::materials::res::Rows::BindingSpans); // MATERIAL_EVAL_BINDING_SPANS
            // Compiled program bins (materials_program_host.hlsli, materials_program_pixel.hlsli).
            builder.ShaderResource(program_res::Bindings, program_res::Rows, program_res::Constants, program_res::Spans, program_res::DynamicOffsets,
                program_res::Dynamic, program_res::InstanceRecords, program_res::Displacement, program_res::ProxyRows);
            // Their footprint feedback (materialFootprint.hlsli), which texture streaming's requests come from.
            builder.UnorderedAccess(program_res::Footprints);
            builder.UnorderedAccess(Builtin::DebugVisualization, Builtin::Material::TextureStreamingFeedbackBuffer);
            builder.ConstantBuffer(Builtin::PerFrameBuffer);
            // The terrain module's frame, the material rows and, with the RVT, its pages and requests. Without the RVT the
            // programs still name the Terrain::Rvt* slots; they bind as absent.
            DeclareBrTerrainSampling(builder, terrainRvtEnabled);
            if (!terrainRvtEnabled) bindings.absentPrefixes = kRvtPrefixes;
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
                uint32_t voxelBin = UINT32_MAX;
                if (materials) (void)materials->TryGetCompileFlagsSlot(MaterialCompileFlags::MaterialCompileVoxel, voxelBin);
                frame.width = resolution.x;
                frame.height = resolution.y;
                frame.constants.emplace_back(VISBUF_VOXEL_MATERIAL_BIN_INDEX, voxelBin);
                frame.constants.emplace_back(kProgramBindingRowsConstant, BrMaterialProgramBindingRows());
                return true;
            }
            case Stage::Evaluate: {
                // Evaluation takes its programs from an update's publication only.
                if (!update || !materials) return false;
                VisitMaterialEvaluationPrograms(*materials, terrainRegion, update->outputType,
                    [&](MaterialCompileFlags, MaterialCompileFlags shaderKey, uint32_t slot) {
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
                        frame.programs.push_back({ static_cast<uint64_t>(shaderKey), slot });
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
                frame.bins = materials ? materials->compileFlagSlotsUsed : 0u;
                return true;
            }
        }

        // The hit classification (stage 7). Histogram and pixel list: the hits and the rows' ray hit bins.
        HostBindings DeclareHitClassify(org::PassBuilder& builder, const std::shared_ptr<org::Buffer>& hits) {
            HostBindings bindings;
            bindings.constants.push_back(ViewConstant(kRayHitsConstant, builder.ShaderResource(hits)));
            builder.ShaderResource(program_res::RayHitBins);
            builder.ConstantBuffer(Builtin::PerFrameBuffer);
            return bindings;
        }

        // Evaluation of hits: the hit, CLod's fetch from the hit's cluster (no visible cluster buffer, no Reyes), and what the
        // program host reads.
        HostBindings DeclareHitEvaluate(org::PassBuilder& builder, const std::shared_ptr<org::ResourceGroup>& clodSlabs,
            const std::shared_ptr<org::Buffer>& hits, bool terrainRvtEnabled) {
            HostBindings bindings;
            bindings.constants.push_back(ViewConstant(kRayHitsConstant, builder.ShaderResource(hits)));
            for (const uint32_t index : { VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX, VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX,
                     VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX, VISBUF_REYES_TESS_TABLE_CONFIGS_DESCRIPTOR_INDEX,
                     VISBUF_REYES_TESS_TABLE_VERTICES_DESCRIPTOR_INDEX, VISBUF_REYES_TESS_TABLE_TRIANGLES_DESCRIPTOR_INDEX })
                bindings.constants.push_back(ValueConstant(index, UINT32_MAX));
            bindings.constants.push_back(ValueConstant(VISBUF_REYES_PATCH_INDEX_BASE, UINT32_MAX));
            if (clodSlabs) builder.ShaderResource(ResourceGroupResolver(clodSlabs));
            builder.ConstantBuffer(kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
            builder.ShaderResource(Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer,
                Builtin::PerObjectBuffer, Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases, Builtin::CameraBuffer,
                Builtin::NormalMatrixBuffer, Builtin::SkeletonResources::InverseBindMatrices, Builtin::SkeletonResources::BoneTransforms,
                Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::PerMaterialDataBuffer, Builtin::Material::TextureStreamingMetadataBuffer,
                Builtin::CLod::GroupChunks, Builtin::CLod::Groups, Builtin::CLod::GroupPageMap, Builtin::CLod::MeshMetadata,
                Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps, Builtin::CLod::AssemblyBoneRemapIndices,
                Builtin::SkeletonResources::InverseSkinMatrices, Builtin::PerMaterialOpenPBRDataBuffer);
            builder.ShaderResource(program_res::Bindings, program_res::Rows, program_res::Constants, program_res::Spans, program_res::DynamicOffsets,
                program_res::Dynamic, program_res::InstanceRecords, program_res::Displacement, program_res::ProxyRows);
            // Materials seen in reflections ask for their mips like any others.
            builder.UnorderedAccess(program_res::Footprints);
            builder.UnorderedAccess(Builtin::DebugVisualization, Builtin::Material::TextureStreamingFeedbackBuffer);
            builder.ConstantBuffer(Builtin::PerFrameBuffer);
            DeclareBrTerrainSampling(builder, terrainRvtEnabled);
            if (!terrainRvtEnabled) bindings.absentPrefixes = kRvtPrefixes;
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
                    [&](MaterialCompileFlags, MaterialCompileFlags shaderKey, uint32_t slot) {
                        const uint64_t key = static_cast<uint64_t>(shaderKey);
                        if (!IsMaterialProgramBinKey(key) || (key & (kMaterialProgramReyesPatchGeometry | kMaterialProgramVoxelGeometry)) != 0u) return;
                        frame.programs.push_back({ key | kMaterialProgramRayHitGeometry, slot });
                    });
                return true;
            default:
                frame.bins = materials ? materials->compileFlagSlotsUsed : 0u;
                return true;
            }
        }
    } // namespace

    std::string BrRayHitResourceName(std::string_view moduleName) {
        // Shared with the primary classification: the pool and cursor its records follow, and the per-bin record words.
        if (moduleName == ::materials::surface::RecordPool || moduleName == ::materials::surface::RecordCursor
            || moduleName == ::materials::evaluation::res::BinRecordWords)
            return std::string(moduleName);
        return "br.reflection-hits/" + std::string(moduleName);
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
        options.programDefines = [](uint64_t key) { return BrMaterialEvaluationProgramDefines(static_cast<MaterialCompileFlags>(key)); };
        options.resourceName = [](std::string_view name) { return BrRayHitResourceName(name); };
        options.classifyDefines = { { L"MATERIALS_HOST_RAY_HITS", L"1" } };
        options.label = ".RayHits";
        options.appendRecords = true;
        return options;
    }

    void VisitMaterialEvaluationPrograms(const PublishedMaterialState& materials, bool terrainEvaluation, uint32_t outputType,
        const std::function<void(MaterialCompileFlags, MaterialCompileFlags, uint32_t)>& consume) {
        for (std::size_t index = 0; index < materials.activeCompileFlags.size(); ++index) {
            const auto flags = materials.activeCompileFlags[index];
            if (index >= materials.activeCompileFlagSlots.size()) continue;
            const uint32_t slot = materials.activeCompileFlagSlots[index];
            if (slot >= materials.compileFlagSlotsUsed) continue;
            // A compiled program's bin is its own key (BrMaterialPrograms.h): no variant bits to fold, and never terrain's.
            if (IsMaterialProgramBinKey(static_cast<uint64_t>(flags))) {
                consume(flags, flags, slot);
                continue;
            }
            // Every other bin is terrain's (stage 14d): a content compile-flag slot's pixels list under its program's bin, so its
            // own bin stays empty (the old-path counters) and has no evaluation variant to dispatch.
            if ((flags & MaterialCompileFlags::MaterialCompileTerrain) == 0) continue;
            if (terrainEvaluation) continue;
            auto key = GetMaterialEvaluationShaderKey(flags);
            if (outputType == OutputType::COLOR) key |= MaterialCompileFlags::MaterialCompileMaterialEvalColorOnly;
            consume(flags, key, slot);
        }
    }

    std::vector<org::modules::PipelineShaderDefine> BrMaterialEvaluationProgramDefines(MaterialCompileFlags shaderKey) {
        std::vector<org::modules::PipelineShaderDefine> defines;
        if (IsMaterialProgramBinKey(static_cast<uint64_t>(shaderKey))) {
            // A compiled program's bin: the renderer's base defines and the program's (materials::evaluation::ProgramBinDefines).
            for (const auto& define : PSOManager::GetInstance().GetShaderDefines(0, MaterialCompileFlags::MaterialCompileNone))
                defines.push_back({ define.Name ? define.Name : L"", define.Value ? define.Value : L"" });
            for (auto& define : BrMaterialProgramDefines(static_cast<uint64_t>(shaderKey))) defines.push_back(std::move(define));
            return defines;
        }
        for (const auto& define : PSOManager::GetInstance().GetShaderDefines(0, shaderKey))
            defines.push_back({ define.Name ? define.Name : L"", define.Value ? define.Value : L"" });
        // The resolve's configuration for the terrain bins (clodResolveCommon.hlsli).
        defines.push_back({ L"VISUTIL_SPECIALIZED_MATERIAL_EVAL", L"1" });
        defines.push_back({ L"VISUTIL_USE_COMPACT_MATERIAL_EVAL", L"1" });
        defines.push_back({ L"VISUTIL_USE_CACHED_VIS_KEY", L"1" });
        defines.push_back({ L"MATERIAL_EVAL_COMPILED_UV_REQUIREMENTS", L"1" });
        defines.push_back({ L"VSM_RECEIVER_SCREEN_TRACE", L"1" });
        if (shaderKey & MaterialCompileFlags::MaterialCompileDoubleSided) defines.push_back({ L"VISUTIL_DOUBLE_SIDED_GBUFFER_RESOLVE", L"1" });
        if ((shaderKey & MaterialCompileFlags::MaterialCompileMultipleUvSets) == 0)
            defines.push_back({ L"MATERIAL_EVAL_SINGLE_UV_SET", L"1" }); // MaterialUvCacheAt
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
        options.programDefines = [](uint64_t key) { return BrMaterialEvaluationProgramDefines(static_cast<MaterialCompileFlags>(key)); };
        return options;
    }

    org::modules::ModulePipeline RequestBrMaterialEvaluationProgram(MaterialCompileFlags shaderKey) {
        materials::evaluation::Options options;
        options.host = &ModuleHost();
        options.programDefines = [](uint64_t key) { return BrMaterialEvaluationProgramDefines(static_cast<MaterialCompileFlags>(key)); };
        return materials::evaluation::SharedProgramCache(options)->Request(static_cast<uint64_t>(shaderKey));
    }
} // namespace br::render
