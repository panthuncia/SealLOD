#include <OIT/Samples/OitSampleSpheres.h>

#include <array>
#include <bit>
#include <memory>
#include <stdexcept>
#include <string>

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include "Render/PassBuilders.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include <OIT/OitAnchors.h>
#include <OIT/OitResourceNames.h>
#include <OIT/OitRootConstants.h>
#include <OIT/Samples/oitSampleSpheresRootConstants.h>

namespace {

    enum class OitSamplePhase : uint8_t { Occupancy, Capture, Shade };

    struct OitSampleSpheresBindings {
        org::modules::ModulePipeline pipeline;
        org::DeclaredViewToken config;
        org::DeclaredViewToken size; // the target whose size is the raster's: occupancy (low resolution) or accumulation
        std::array<org::DeclaredViewToken, 3> colors{};
        bool shade = false;
    };

    struct OitSampleSpheresFrame {
        uint32_t width = 0, height = 0;
        OitSampleSpheresParams params;
        bool operator==(const OitSampleSpheresFrame&) const = default;
    };

    class OitSampleSpheresPass final
        : public org::TypedRenderGraphPass<OitSampleSpheresPass, OitSampleSpheresFrame, OitSampleSpheresBindings> {
    public:
        OitSampleSpheresPass(org::modules::IModulePipelineService& pipelines, OitSamplePhase phase, OitSampleSpheresParams params)
            : m_pipelines(pipelines), m_phase(phase), m_params(params) {}

        OitSampleSpheresBindings Declare(org::PassBuilder& builder) {
            OitSampleSpheresBindings bindings;
            builder.ShaderResource(oit::in::Cameras, oit::in::LinearDepth);
            builder.ConstantBuffer(oit::in::FrameConstants);
            bindings.config = builder.ShaderResource(oit::res::Config);

            org::modules::GraphicsPipelineDesc pipeline;
            pipeline.vertex = org::modules::PipelineShaderSource{ L"OitShaders/samples/oitSampleSpheres.hlsl", L"OitSampleSpheresVSMain", L"vs_6_6" };
            rhi::RasterState raster{};
            raster.fill = rhi::FillMode::Solid;
            raster.cull = rhi::CullMode::None;
            pipeline.raster = raster;
            rhi::DepthStencilState depth{};
            depth.depthEnable = false;
            depth.depthWrite = false;
            pipeline.depth = depth;
            pipeline.depthFormat = rhi::Format::Unknown;
            pipeline.sample = rhi::SampleDesc{ 1, 0 };
            pipeline.topology = rhi::PrimitiveTopology::TriangleStrip;
            rhi::BlendState blend{};
            rhi::RenderTargets targets{};

            switch (m_phase) {
            case OitSamplePhase::Occupancy:
                pipeline.name = "OitSample.Spheres.Occupancy.PSO";
                pipeline.pixel = org::modules::PipelineShaderSource{ L"OitShaders/samples/oitSampleSpheres.hlsl", L"OitSampleSpheresOccupancyPSMain", L"ps_6_6" };
                bindings.size = builder.UnorderedAccess(oit::res::Occupancy);
                builder.UnorderedAccess(oit::res::OccupancySliceMask);
                blend.numAttachments = 0;
                break;
            case OitSamplePhase::Capture:
                // The same access as CLod's capture raster (occupancy too), so the two providers share one state.
                pipeline.name = "OitSample.Spheres.Capture.PSO";
                pipeline.pixel = org::modules::PipelineShaderSource{ L"OitShaders/samples/oitSampleSpheres.hlsl", L"OitSampleSpheresCapturePSMain", L"ps_6_6" };
                bindings.size = builder.UnorderedAccess(oit::res::Occupancy);
                builder.UnorderedAccess(oit::res::Extinction, oit::res::ChromaticExtinction);
                blend.numAttachments = 0;
                break;
            case OitSamplePhase::Shade: {
                pipeline.name = "OitSample.Spheres.Shade.PSO";
                pipeline.pixel = org::modules::PipelineShaderSource{ L"OitShaders/samples/oitSampleSpheres.hlsl", L"OitSampleSpheresShadePSMain", L"ps_6_6" };
                builder.ShaderResource(oit::res::IntegratedTransmittance, oit::res::ZeroTransmittanceSlice);
                const auto target = [&](std::string_view resource) { return builder.RenderTarget(resource).View(); };
                bindings.colors = { target(oit::res::Accumulation), target(oit::res::Normalization), target(oit::res::ShadingExtinction) };
                bindings.size = bindings.colors[0];
                bindings.shade = true;
                // The shading targets accumulate (one, one), as every provider's shading raster does.
                blend.numAttachments = 3;
                for (uint32_t i = 0; i < 3; ++i) {
                    auto& attachment = blend.attachments[i];
                    attachment.enable = true;
                    attachment.srcColor = rhi::BlendFactor::One;
                    attachment.dstColor = rhi::BlendFactor::One;
                    attachment.colorOp = rhi::BlendOp::Add;
                    attachment.srcAlpha = rhi::BlendFactor::One;
                    attachment.dstAlpha = rhi::BlendFactor::One;
                    attachment.alphaOp = rhi::BlendOp::Add;
                    attachment.writeMask = rhi::ColorWriteEnable::All;
                }
                targets.count = 3;
                for (uint32_t i = 0; i < 3; ++i) targets.formats[i] = rhi::Format::R16G16B16A16_Float;
                break;
            }
            }
            pipeline.blend = blend;
            pipeline.renderTargets = targets;
            bindings.pipeline = m_pipelines.DeclarePipeline(pipeline);
            return bindings;
        }

        OitSampleSpheresFrame Prepare(const OitSampleSpheresBindings& bindings, const org::PassPrepareContext& preparation) const {
            OitSampleSpheresFrame frame;
            const auto& size = preparation.Describe(bindings.size);
            frame.width = size.texture.width;
            frame.height = size.texture.height;
            frame.params = m_params;
            return frame;
        }

        static void Record(const OitSampleSpheresBindings& bindings, const OitSampleSpheresFrame& frame, org::PassRecordContext& context) {
            if (!frame.width || !frame.height || !frame.params.count) return;
            std::array<rhi::ColorAttachment, 3> colors{};
            rhi::PassBeginInfo pass{};
            if (bindings.shade) {
                for (uint32_t i = 0; i < 3; ++i) {
                    colors[i].rtv = context.View(bindings.colors[i]);
                    colors[i].loadOp = rhi::LoadOp::Load;
                    colors[i].storeOp = rhi::StoreOp::Store;
                }
                pass.colors = { colors.data(), static_cast<uint32_t>(colors.size()) };
            }
            pass.width = frame.width;
            pass.height = frame.height;
            pass.debugName = "OIT sample spheres";
            auto& commands = context.Commands();
            commands.BeginPass(pass);
            commands.SetPrimitiveTopology(rhi::PrimitiveTopology::TriangleStrip);
            context.BindGraphicsPipeline(bindings.pipeline);
            org::modules::record::MiscConstants constants{};
            const auto& p = frame.params;
            constants[OIT_SAMPLE_SPHERES_CONFIG_DESCRIPTOR_INDEX] = context.Index(bindings.config);
            constants[OIT_SAMPLE_SPHERES_CENTER_X] = std::bit_cast<uint32_t>(p.center[0]);
            constants[OIT_SAMPLE_SPHERES_CENTER_Y] = std::bit_cast<uint32_t>(p.center[1]);
            constants[OIT_SAMPLE_SPHERES_CENTER_Z] = std::bit_cast<uint32_t>(p.center[2]);
            constants[OIT_SAMPLE_SPHERES_RING_RADIUS] = std::bit_cast<uint32_t>(p.ringRadius);
            constants[OIT_SAMPLE_SPHERES_SPHERE_RADIUS] = std::bit_cast<uint32_t>(p.sphereRadius);
            constants[OIT_SAMPLE_SPHERES_COUNT] = p.count;
            constants[OIT_SAMPLE_SPHERES_ALPHA] = std::bit_cast<uint32_t>(p.alpha);
            constants[OIT_SAMPLE_SPHERES_LOW_RESOLUTION] = bindings.shade ? 0u : 1u;
            org::modules::record::PushMiscConstants(context, constants);
            commands.Draw(4, p.count, 0, 0);
            commands.EndPass();
        }

    private:
        org::modules::IModulePipelineService& m_pipelines;
        OitSamplePhase m_phase;
        OitSampleSpheresParams m_params;
    };

} // namespace

void OitSampleSpheresExtension::GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>& outPasses)
{
    if (m_options.enabled && !m_options.enabled()) return;
    auto* pipelines = m_options.host ? m_options.host->GetService<org::modules::IModulePipelineService>() : nullptr;
    if (!pipelines) throw std::logic_error("OitSampleSpheresExtension needs a module host with an IModulePipelineService");
    const auto add = [&](const char* name, OitSamplePhase phase, std::string_view begin, std::string_view end) {
        auto desc = org::ExternalPassDesc::Render(name, std::make_shared<OitSampleSpheresPass>(*pipelines, phase, m_options.params));
        desc.At(org::ExternalInsertPoint::Between(std::string(begin), std::string(end)));
        outPasses.push_back(std::move(desc));
    };
    add("OitSample::SpheresOccupancyPass", OitSamplePhase::Occupancy, oit::kOccupancyBegin, oit::kOccupancyEnd);
    add("OitSample::SpheresCapturePass", OitSamplePhase::Capture, oit::kCaptureBegin, oit::kCaptureEnd);
    add("OitSample::SpheresShadePass", OitSamplePhase::Shade, oit::kShadeBegin, oit::kShadeEnd);
}
