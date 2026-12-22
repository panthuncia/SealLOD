#pragma once

#include <bit>
#include <mutex>

#include "BuiltinResources.h"
#include "Integrations/CLod/BrCLodBindings.h"
#include "Render/PassBuilders.h"
#include "Resources/Buffers/Buffer.h"
#include "Runtime/GraphIntegration/Resolvers/ResourceGroupResolver.h"
#include "Runtime/Device/DeviceManager.h"
#include "Runtime/Settings/SettingsManager.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include <ORGClusterLOD/Runtime/CLodRayTracing.h>
#include <BasicRenderer/Pipeline/PipelineDesc.h>
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "Resources/PixelBuffer.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include <ORGClusterLOD/RootConstants/clodRayTracingSetupRootConstants.h>
#include <ORGMaterials/ClosureLighting.h>
#include <ORGMaterials/SurfaceContract.h>
#include "Integrations/Materials/BrSurfaceNames.h"

#include "Integrations/Materials/Evaluation/BrMaterialEvaluation.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

// Ray traced reflections, in two passes around the hit classification (docs/material/Materials_Cutover.md stage 7):
//   - Trace: one mirror ray per pixel, its hit recorded in the hit buffer (rayTracedReflections.hlsl). Without a ray tracing
//     scene it records no hits.
//   - the hit classification (BrMaterialEvaluation.h MakeBrMaterialHitEvaluationOptions): hits on materials live on a program
//     are listed by program and evaluated into the hit surface (the surface planes under BrRayHitResourceName).
//   - Shade: lights the hit surface (rayTracedReflectionProgramShade.hlsl). This pass names the hit surface's planes under the
//     surface's names, so the shared surface loads read them. Every hit shades through its program, terrain's included
//     (OP7.3); a hit whose row has no ray hit bin yet is not shaded.
// The hit buffer holds one 80-byte record per pixel (rayTracedReflectionHitRecord.hlsli).
inline constexpr uint32_t kRayTracedReflectionHitStride = 80u;

struct RayTracedReflectionsFrameData {
    std::shared_ptr<org::clod::ICLodRayTracingScene> service;
    uint32_t width = 0u;
    uint32_t height = 0u;
    float maxDistance = 0.0f;
    float roughnessCutoff = 0.0f;
    uint32_t frame = 0u;
};

struct RayTracedReflectionsBindings {
    bool trace = true;
    br::PipelineState tracePipeline, clearPipeline;                                    // Trace
    br::PipelineState programShadePipeline;                                            // Shade
    org::DeclaredViewToken outputShader, outputCpu, hits;
};

class RayTracedReflectionsPass
    : public org::TypedRenderGraphPass<RayTracedReflectionsPass,
          RayTracedReflectionsFrameData, RayTracedReflectionsBindings> {
public:
    enum class Mode { Trace, Shade };

    RayTracedReflectionsPass(Mode mode, std::shared_ptr<org::Buffer> hits, std::shared_ptr<org::ResourceGroup> slabs)
        : m_mode(mode), m_hits(std::move(hits)), m_slabs(std::move(slabs)) {}

    // The hit buffer both passes and the hit classification share, at render resolution.
    static std::shared_ptr<org::Buffer> CreateHitBuffer() {
        const auto resolution = SettingsManager::GetInstance().getSettingGetter<DirectX::XMUINT2>("renderResolution")();
        auto hits = org::clod::CreateAliasedUnmaterializedStructuredBuffer(uint64_t(resolution.x) * resolution.y, kRayTracedReflectionHitStride, true, false, false, false);
        hits->SetName("CLod RT reflection hits");
        return hits;
    }

    RayTracedReflectionsBindings Declare(org::PassBuilder& builder) {
        RayTracedReflectionsBindings bindings{};
        bindings.trace = m_mode == Mode::Trace;
        // Ray queries against clusters need shader model 6.10.
        const auto sm610 = [](br::ComputePipelineDesc desc) {
            desc.shader.target = L"cs_6_10";
            return desc;
        };
        builder.ConstantBuffer(Builtin::PerFrameBuffer);
        builder.ConstantBuffer(br::render::kBrCLodFrameResource); // CLod::Frame (clodFetch reads it)
        builder.ShaderResource(Builtin::CameraBuffer, Builtin::Environment::CurrentPrefilteredCubemap);
        builder.ShaderResource(Builtin::PrimaryCamera::VisibilityTexture, Builtin::Light::InfoBuffer, Builtin::Light::ActiveLightIndices,
            Builtin::Environment::InfoBuffer, Builtin::Environment::IrradianceSHBuffer, Builtin::PerMeshBuffer, Builtin::CLod::AssemblyMaterialBases, Builtin::PerMaterialDataBuffer, kPerMaterialCoverageBuffer,
            Builtin::PerMeshInstanceBuffer, Builtin::InstanceDrawRecordBuffer, Builtin::PerInstanceTransformBuffer, Builtin::PerObjectBuffer,
            Builtin::NormalMatrixBuffer, Builtin::CLod::MeshMetadata, Builtin::CLod::Groups,
            Builtin::CLod::GroupChunks, Builtin::CLod::GroupPageMap, Builtin::CLod::AssemblyTransforms, Builtin::CLod::AssemblyBoneRemaps,
            Builtin::CLod::AssemblyBoneRemapIndices, Builtin::SkeletonResources::InverseBindMatrices, Builtin::SkeletonResources::BoneTransforms,
            Builtin::SkeletonResources::SkinningInstanceInfo, Builtin::Material::TextureStreamingMetadataBuffer,
            Builtin::Light::DirectionalLightCascadeBuffer,
            Builtin::Noise::BlueNoise2D);
        // Hits are lit through the shared slab closure API: the tables.
        ::org::materials::DeclareClosureLighting(builder, { .surface = false });
        if (m_slabs) builder.ShaderResource(ResourceGroupResolver(m_slabs));
        // Materials seen in reflections ask for their mips like any others.
        builder.UnorderedAccess(Builtin::Material::TextureStreamingFeedbackBuffer);
        bindings.hits = builder.UnorderedAccess(m_hits).View();
        org::clod::DeclareCLodRayTracing(builder);
        if (m_mode == Mode::Trace) {
            // The primary surface the rays leave from.
            builder.ShaderResource(Builtin::Color::HDRColorTarget, Builtin::PrimaryCamera::DepthTexture, Builtin::Surface::NormalRoughness,
                Builtin::Surface::SpecularAo, Builtin::Surface::SlabHeader);
            bindings.tracePipeline = br::render::DeclarePipeline(br::render::CLodRtComputePipeline(L"Shaders/Reflections/rayTracedReflections.hlsl",
                L"CLodRtReflectionTraceCS", "CLod.RayTracing.ReflectionTrace.PSO"));
            bindings.clearPipeline = br::render::DeclarePipeline(br::render::CLodRtComputePipeline(L"Shaders/Reflections/rayTracedReflections.hlsl",
                L"CLodRtReflectionClearCS", "CLod.RayTracing.ReflectionClear.PSO"));
            const auto output = builder.UnorderedAccessClear(Builtin::PostProcessing::ScreenSpaceReflections);
            bindings.outputShader = output.View(0);
            bindings.outputCpu = output.View(1);
            return bindings;
        }
        // The program hits' shade: the hit surface under the surface's names.
        for (const std::string_view plane : ::org::materials::surface::TargetNames(::org::materials::surface::kLightingRead, br::render::BrSurfaceHostNaming())) {
            const std::string host = br::render::BrRayHitResourceName(plane);
            if (host == plane) {
                builder.ShaderResource(plane);
                continue;
            }
            builder.NameUse(org::ResourceIdentifier{ plane }, builder.ShaderResource(std::string_view{ host }));
        }
        builder.ShaderResource(br::render::program_res::RowRecords);
        bindings.programShadePipeline = br::render::DeclarePipeline(sm610(br::render::ComputePipeline(
            L"Shaders/Reflections/rayTracedReflectionProgramShade.hlsl", L"CLodRtReflectionProgramShadeCS", "CLod.RayTracing.ReflectionProgramShade.PSO",
            { { L"PSO_IMAGE_BASED_LIGHTING", L"1" }, { L"PSO_DEFERRED", L"1" } })));
        const auto output = builder.UnorderedAccess(Builtin::PostProcessing::ScreenSpaceReflections);
        bindings.outputShader = output.View(0);
        return bindings;
    }

    RayTracedReflectionsFrameData Prepare(const RayTracedReflectionsBindings&, const org::PassPrepareContext& preparation) const {
        RayTracedReflectionsFrameData frame{};
        const auto* context = preparation.preparationData ? preparation.preparationData->Get<UpdateContext>() : nullptr;
        if (!context) return frame;
        frame.service = context->clodRayTracingSystem;
        frame.width = context->renderResolution.x;
        frame.height = context->renderResolution.y;
        auto& settings = SettingsManager::GetInstance();
        frame.maxDistance = settings.getSettingGetter<float>("rayTracedReflectionMaxDistance")();
        frame.roughnessCutoff = settings.getSettingGetter<float>("rayTracedReflectionRoughnessCutoff")();
        frame.frame = static_cast<uint32_t>(context->frameIndex);
        return frame;
    }

    static void Record(const RayTracedReflectionsBindings& bindings, const RayTracedReflectionsFrameData& frame, org::PassRecordContext& recording) {
        const uint32_t groupsX = (frame.width + 7u) / 8u;
        const uint32_t groupsY = (frame.height + 7u) / 8u;
        br::render::MiscConstants constants{};
        constants[CLOD_RT_SEC_OUTPUT_UAV] = recording.Index(bindings.outputShader);
        constants[CLOD_RT_SEC_HITS_UAV] = recording.Index(bindings.hits);
        constants[CLOD_RT_SEC_FRAME] = frame.frame;
        constants[CLOD_RT_SEC_MAX_DISTANCE] = std::bit_cast<uint32_t>(frame.maxDistance);
        constants[CLOD_RT_SEC_ROUGHNESS_CUTOFF] = std::bit_cast<uint32_t>(frame.roughnessCutoff);
        bool traced = false;
        if (frame.service) {
            std::scoped_lock lock(frame.service->FrameOperationMutex());
            if (frame.service->HasTlas()) {
                constants[CLOD_RT_SEC_TLAS_SRV] = frame.service->GetTlasSrv();
                constants[CLOD_RT_SEC_CLAS_INFO_SRV] = frame.service->GetClasInfoSrv();
                constants[CLOD_RT_SEC_INSTANCE_ROWS_SRV] = frame.service->GetInstanceRowsSrv();
                if (bindings.trace) {
                    recording.BindComputePipeline(bindings.tracePipeline);
                    br::render::PushMiscConstants(recording, constants);
                    recording.Commands().Dispatch(groupsX, groupsY, 1u);
                } else {
                    recording.BindComputePipeline(bindings.programShadePipeline);
                    br::render::PushMiscConstants(recording, constants);
                    recording.Commands().Dispatch(groupsX, groupsY, 1u);
                }
                traced = true;
            }
        }
        // No scene: the trace records no hits and clears the output, so the classification and the shades find nothing.
        if (!traced && bindings.trace) {
            recording.BindComputePipeline(bindings.clearPipeline);
            br::render::PushMiscConstants(recording, constants);
            recording.Commands().Dispatch(groupsX, groupsY, 1u);
        }
    }

private:
    Mode m_mode;
    std::shared_ptr<org::Buffer> m_hits;
    std::shared_ptr<org::ResourceGroup> m_slabs;
};
