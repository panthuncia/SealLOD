#pragma once

#include <ORGCORTAO/Cortao.h>
#include <functional>

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Pipeline/PassSupport/RecordHelpers.h"
#include "Runtime/Device/DeviceManager.h"
#include "Pipeline/PipelineState/PSOManager.h"
#include "BasicRenderer/Extensions/RenderContext.h"
#include "BasicRenderer/Scene/Scene.h"
#include "PostProcessing/AmbientOcclusion/AmbientOcclusionSettings.h"
#include "Pipeline/PipelineState/PipelineDescs.h"
#include "Pipeline/PassSupport/PassRevision.h"
#include <ORGMaterials/ClosureLighting.h>
#include "Integrations/Materials/BrSurfaceNames.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"

// One draw per lighting class (specularIBL.hlsl SPECULAR_IBL_CLASS): the simple pixels with the one-closure surface, the
// complex ones with the any-class surface, and, while a compiled program stores 4-closure pixels, those with the 4-closure
// surface (docs/material/Materials_Program_Bins.md). Each discards the others' pixels.
struct SpecularIBLBindings {
    br::PipelineState simplePipeline;
    br::PipelineState complexPipeline;
    br::PipelineState fourClosurePipeline;
    org::DeclaredViewToken target;
    ScreenSpaceAOMode screenSpaceAO = ScreenSpaceAOMode::Off;
};
struct SpecularIBLFrame {
    uint32_t width = 0, height = 0;
    bool fourClosures = false; // BrMaxStoredClosures: the third draw runs
    bool operator==(const SpecularIBLFrame&) const = default;
};

class SpecularIBLPass : public org::TypedRenderGraphPass<SpecularIBLPass,
    SpecularIBLFrame, SpecularIBLBindings> {
public:
    SpecularIBLPass() {
        m_screenSpaceAOMode = br::ambient_occlusion::ReadScreenSpaceAOMode();
    }

    SpecularIBLBindings Declare(org::PassBuilder& builder) {
        builder.ShaderResource(Builtin::PostProcessing::ScreenSpaceReflections,
            Builtin::Environment::InfoBuffer,
            Builtin::Environment::IrradianceSHBuffer,
            Builtin::PrimaryCamera::DepthTexture,
            Builtin::Environment::PrefilteredCubemapsGroup,
            Builtin::CameraBuffer);
        // The stored surface (header, record offset, pool) and the closure tables (FormSurfaceLoad).
        ::org::materials::DeclareClosureLighting(builder, { .naming = br::render::BrSurfaceHostNaming() });
        builder.ConstantBuffer(Builtin::PerFrameBuffer);

        builder.UnorderedAccess(Builtin::DebugVisualization);

        if (m_screenSpaceAOMode == ScreenSpaceAOMode::XeGTAO) {
            builder.ShaderResource(Builtin::GTAO::OutputAOTerm);
        } else if (m_screenSpaceAOMode == ScreenSpaceAOMode::CORTAO) {
            builder.ShaderResource(org::cortao::res::OutputAO);
        }
        m_simplePipeline = br::render::DeclarePipeline(PipelineDesc("SpecularIBL.PSO", L"2"));
        m_complexPipeline = br::render::DeclarePipeline(PipelineDesc("SpecularIBL.Complex.PSO", L"4"));
        m_fourClosurePipeline = br::render::DeclarePipeline(PipelineDesc("SpecularIBL.FourClosures.PSO", L"5"));
        return {m_simplePipeline, m_complexPipeline, m_fourClosurePipeline, builder.RenderTarget(org::ResourceIdentifier{Builtin::Color::HDRColorTarget}),
            m_screenSpaceAOMode};
    }
    // Kept recordings (M6 step 5): the target's size is the graph's, so the pipelines' builds and the four-closure draw, which
    // a committed material turns on without a rebuild, name the recording.
    void Revision(std::vector<uint64_t>& out) const {
        br::render::AppendRevision(out, br::render::BrMaxStoredClosures() > 3u);
        br::render::AppendPipelineRevision(out, m_simplePipeline);
        br::render::AppendPipelineRevision(out, m_complexPipeline);
        br::render::AppendPipelineRevision(out, m_fourClosurePipeline);
    }

    void Initialize() {}

    SpecularIBLFrame Prepare(const SpecularIBLBindings& bindings,
        const org::PassPrepareContext& preparation) const {
        const auto& desc = preparation.Describe(bindings.target);
        return {desc.texture.width, desc.texture.height, br::render::BrMaxStoredClosures() > 3u};
    }

    static void Record(const SpecularIBLBindings& bindings, const SpecularIBLFrame& frame,
        org::PassRecordContext& context) {
        br::render::MiscConstants constants{};
        constants[MiscScreenSpaceAOMode] = static_cast<uint32_t>(bindings.screenSpaceAO);
        constants[MiscSpecularIblFourClosureDraw] = frame.fourClosures ? 1u : 0u;
        br::render::DrawFullscreen(context, bindings.simplePipeline, constants, br::render::ColorTarget(context, bindings.target),
            frame.width, frame.height);
        br::render::DrawFullscreen(context, bindings.complexPipeline, constants, br::render::ColorTarget(context, bindings.target),
            frame.width, frame.height);
        if (frame.fourClosures) {
            br::render::DrawFullscreen(context, bindings.fourClosurePipeline, constants,
                br::render::ColorTarget(context, bindings.target), frame.width, frame.height);
        }
    }

    void ShutdownPass() {
        // Cleanup the render pass
    }

private:

    ScreenSpaceAOMode m_screenSpaceAOMode = ScreenSpaceAOMode::Off;
    br::PipelineState m_simplePipeline;
    br::PipelineState m_complexPipeline;
    br::PipelineState m_fourClosurePipeline;

    static br::GraphicsPipelineDesc PipelineDesc(const char* name, const wchar_t* lightingClass) {
        br::GraphicsPipelineDesc desc;
        desc.name = name;
        desc.defines.push_back({L"SPECULAR_IBL_CLASS", lightingClass});
        desc.vertex = {L"shaders/fullscreenVS.hlsli", L"FullscreenVSMain", L"vs_6_6"};
        desc.pixel = {L"shaders/specularIBL.hlsl",   L"PSMain",           L"ps_6_6"};

        rhi::RasterState rs{};
        rs.fill = rhi::FillMode::Solid;
        rs.cull = rhi::CullMode::None;
        rs.frontCCW = false;
        desc.raster = rs;

        rhi::BlendState bs{};
        bs.alphaToCoverage = false;
        bs.independentBlend = false;
        bs.numAttachments = 1;
        {
            auto& a0 = bs.attachments[0];
            a0.enable = true;
            a0.srcColor = rhi::BlendFactor::One;
            a0.dstColor = rhi::BlendFactor::One;
            a0.colorOp = rhi::BlendOp::Add;

            a0.srcAlpha = rhi::BlendFactor::Zero;
            a0.dstAlpha = rhi::BlendFactor::One;
            a0.alphaOp = rhi::BlendOp::Add;

            a0.writeMask = rhi::ColorWriteEnable::All;
        }
        desc.blend = bs;

        // No depth-stencil state and no DSV format.

        rhi::RenderTargets rts{};
        rts.count = 1;
        rts.formats[0] = rhi::Format::R16G16B16A16_Float;
        desc.renderTargets = rts;

        desc.sample = rhi::SampleDesc{1, 0};
        desc.topology = rhi::PrimitiveTopology::TriangleStrip;
        return desc;
    }
};
