#include "Transparency/GraphIntegration/CLodAlphaVariant.h"

#include <algorithm>
#include <string_view>
#include <unordered_set>

#include <DirectXMath.h>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodHost.h"
#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITAdaptiveFitPass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITAdaptiveFitUpdatePass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITDepthWarpPass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITEarlyDepthBuildPass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITEarlyDepthPass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITIntegratePass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITOccupancyHistogramPass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITOccupancyRemapPass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITResolvePass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITSetupPass.h"
#include "Transparency/AVBOIT/RenderPasses/AVBOITSparseClearPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/ClearDeepVisibilityPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/ClusterRasterizationPass.h"
#include "VirtualGeometry/Rasterization/RenderPasses/DeepVisibilityResolvePass.h"
#include "VirtualGeometry/Reyes/RenderPasses/ReyesDeepVisibilityRasterizationPass.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "BasicRenderer/Pipeline/RenderPhase.h"
#include "Resources/PixelBuffer.h"

namespace {

constexpr std::string_view kTransparentExtinctionSetupPassName = "TransparentExtinctionSetupPass";
constexpr std::string_view kTransparentExtinctionOccupancyPassName = "TransparentExtinctionOccupancyPass";
constexpr std::string_view kTransparentExtinctionOccupancyHistogramPassName = "TransparentExtinctionOccupancyHistogramPass";
constexpr std::string_view kTransparentExtinctionAdaptiveFitPassName = "TransparentExtinctionAdaptiveFitPass";
constexpr std::string_view kTransparentExtinctionAdaptiveFitUpdatePassName = "TransparentExtinctionAdaptiveFitUpdatePass";
constexpr std::string_view kTransparentExtinctionDepthWarpPassName = "TransparentExtinctionDepthWarpPass";
constexpr std::string_view kTransparentExtinctionOccupancyRemapPassName = "TransparentExtinctionOccupancyRemapPass";
constexpr std::string_view kTransparentExtinctionSparseClearPassName = "TransparentExtinctionSparseClearPass";
constexpr std::string_view kTransparentExtinctionCapturePassName = "TransparentExtinctionCapturePass";
constexpr std::string_view kTransparentVBOITEarlyDepthBuildPassName = "TransparentVBOITEarlyDepthBuildPass";
constexpr std::string_view kTransparentVBOITEarlyDepthPassName = "TransparentVBOITEarlyDepthPass";
constexpr std::string_view kTransparentTransmittanceIntegratePassName = "TransparentTransmittanceIntegratePass";
constexpr std::string_view kTransparentVBOITShadePassName = "TransparentVBOITShadePass";
constexpr std::string_view kTransparentVBOITResolvePassName = "TransparentVBOITResolvePass";

// The render size the graph is built for: the host's (CLodFrameSource().BuildRenderSize; BasicRenderer's is the frame build's
// size, which its settings snapshot also holds as renderResolution, or the setting outside a build).
DirectX::XMUINT2 BuildRenderResolution()
{
    const auto size = br::render::CLodFrameSource().BuildRenderSize();
    return { size.width, size.height };
}

DirectX::XMUINT2 GetAVBOITLowResolution(const DirectX::XMUINT2& renderResolution)
{
    const uint32_t downsampleFactor = (std::max)(1u, CLodAVBOITDefaultDownsampleFactor);
    return {
        (std::max)(1u, (renderResolution.x + downsampleFactor - 1u) / downsampleFactor),
        (std::max)(1u, (renderResolution.y + downsampleFactor - 1u) / downsampleFactor)
    };
}

org::TextureDescription CreateAVBOITOccupancyDescription()
{
    org::TextureDescription desc;
    const auto renderResolution = BuildRenderResolution();
    const auto lowResolution = GetAVBOITLowResolution(renderResolution);

    desc.channels = 1;
    desc.format = rhi::Format::R32_Float;
    desc.hasSRV = true;
    desc.srvFormat = rhi::Format::R32_Float;
    desc.hasUAV = true;
    desc.uavFormat = rhi::Format::R32_Float;
    desc.hasNonShaderVisibleUAV = true;
    desc.allowAlias = true;
    desc.imageDimensions.push_back(org::ImageDimensions{ lowResolution.x, lowResolution.y, 0, 0 });
    return desc;
}

org::TextureDescription CreateAVBOITSliceVolumeDescription()
{
    org::TextureDescription desc = CreateAVBOITOccupancyDescription();
    desc.isArray = true;
    desc.arraySize = CLodAVBOITDefaultSliceCount;
    return desc;
}

org::TextureDescription CreateAVBOITExtinctionDescription()
{
    org::TextureDescription desc = CreateAVBOITSliceVolumeDescription();
    desc.format = rhi::Format::R32_UInt;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.uavFormat = rhi::Format::R32_UInt;
    return desc;
}

org::TextureDescription CreateAVBOITChromaticExtinctionDescription()
{
    org::TextureDescription desc = CreateAVBOITSliceVolumeDescription();
    desc.channels = 1;
    desc.arraySize = CLodAVBOITDefaultSliceCount * 3u;
    desc.format = rhi::Format::R32_UInt;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.uavFormat = rhi::Format::R32_UInt;
    return desc;
}

org::TextureDescription CreateAVBOITIntegratedTransmittanceDescription()
{
    org::TextureDescription desc = CreateAVBOITSliceVolumeDescription();
    desc.channels = 4;
    desc.format = rhi::Format::R16G16B16A16_Float;
    desc.srvFormat = rhi::Format::R16G16B16A16_Float;
    desc.uavFormat = rhi::Format::R16G16B16A16_Float;
    return desc;
}

org::TextureDescription CreateAVBOITZeroTransmittanceSliceDescription()
{
    org::TextureDescription desc = CreateAVBOITOccupancyDescription();
    desc.format = rhi::Format::R32_UInt;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.uavFormat = rhi::Format::R32_UInt;
    return desc;
}

org::TextureDescription CreateAVBOITOccupancySliceMaskDescription()
{
    return CreateAVBOITZeroTransmittanceSliceDescription();
}

org::TextureDescription CreateAVBOITAccumulationDescription()
{
    org::TextureDescription desc;
    const auto renderResolution = BuildRenderResolution();

    desc.channels = 4;
    desc.format = rhi::Format::R16G16B16A16_Float;
    desc.hasSRV = true;
    desc.srvFormat = rhi::Format::R16G16B16A16_Float;
    desc.hasRTV = true;
    desc.rtvFormat = rhi::Format::R16G16B16A16_Float;
    desc.clearColor[0] = 0.0f;
    desc.clearColor[1] = 0.0f;
    desc.clearColor[2] = 0.0f;
    desc.clearColor[3] = 0.0f;
    desc.allowAlias = true;
    desc.imageDimensions.push_back(org::ImageDimensions{ renderResolution.x, renderResolution.y, 0, 0 });
    return desc;
}

org::TextureDescription CreateAVBOITNormalizationDescription()
{
    return CreateAVBOITAccumulationDescription();
}

org::TextureDescription CreateAVBOITShadingExtinctionDescription()
{
    return CreateAVBOITAccumulationDescription();
}

org::TextureDescription CreateAVBOITEarlyDepthDescription()
{
    org::TextureDescription desc;
    const auto renderResolution = BuildRenderResolution();

    desc.channels = 1;
    desc.format = rhi::Format::R32_Typeless;
    desc.hasSRV = true;
    desc.srvFormat = rhi::Format::R32_Float;
    desc.hasDSV = true;
    desc.dsvFormat = rhi::Format::D32_Float;
    desc.clearColor[0] = 1.0f;
    desc.clearColor[1] = 0.0f;
    desc.clearColor[2] = 0.0f;
    desc.clearColor[3] = 0.0f;
    desc.allowAlias = true;
    desc.imageDimensions.push_back(org::ImageDimensions{ renderResolution.x, renderResolution.y, 0, 0 });
    return desc;
}

org::ExternalInsertPoint MakeTransparentTailInsertPoint()
{
    auto insertPoint = org::ExternalInsertPoint::After("LightCullingPass");
    insertPoint.after.push_back("CLodShadow::VirtualShadowClearDirtyBitsPass");
    insertPoint.before.push_back("Screen-Space Reflections Pass");
    insertPoint.before.push_back("UpscalingPass");
    insertPoint.before.push_back("luminanceHistogramPass");
    return insertPoint;
}

org::ExternalInsertPoint MakeTransparentCompositeInsertPoint()
{
    auto insertPoint = org::ExternalInsertPoint::After("Specular IBL & SSR Composite Pass");
    insertPoint.after.push_back("SkyboxPass");
    insertPoint.after.push_back("Screen-Space Reflections Pass");
    insertPoint.before.push_back("DebugGridPass");
    insertPoint.before.push_back("UpscalingPass");
    insertPoint.before.push_back("luminanceHistogramPass");
    insertPoint.before.push_back("TonemappingPass");
    return insertPoint;
}

} // namespace

CLodAlphaVariant::CLodAlphaVariant(uint32_t maxVisibleClusters, CLodExtensionOptions options)
    : m_pipeline(CLodExtensionType::AlphaBlend, maxVisibleClusters, std::move(options))
{
    // The same order as before the split: the pipeline's buffers, then the transparency buffers, then the usage hints.
    InitializeDeepVisibilityResources();
    InitializeAVBOITResources();
    m_pipeline.TagResourceUsages();
    TagResourceUsages();
}

CLodAlphaVariant::~CLodAlphaVariant() = default;

void CLodAlphaVariant::GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& outPasses)
{
    m_pipeline.GatherStructuralPasses(rg, *this, outPasses);
}

void CLodAlphaVariant::InitializeDeepVisibilityResources()
{
    const auto& traits = GetVariantTraits(m_pipeline.Type());
    if (traits.rasterOutputKind != CLodRasterOutputKind::DeepVisibility) {
        return;
    }


    m_deepVisibilityNodesBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodDeepVisibilityNode),
        true,
        false,
        false,
        true);
    m_deepVisibilityNodesBuffer->SetName(MakeVariantResourceName(traits, "Deep Visibility Nodes Buffer"));

    m_deepVisibilityCounterBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, true);
    m_deepVisibilityCounterBuffer->SetName(MakeVariantResourceName(traits, "Deep Visibility Counter Buffer"));
    PublishCLodResource<CLodDeepVisibilityCounterTag>(m_pipeline.Options().buildContext.get(), traits, m_deepVisibilityCounterBuffer);

    m_deepVisibilityOverflowCounterBuffer = CreateAliasedUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, true);
    m_deepVisibilityOverflowCounterBuffer->SetName(MakeVariantResourceName(traits, "Deep Visibility Overflow Counter Buffer"));
    PublishCLodResource<CLodDeepVisibilityOverflowCounterTag>(m_pipeline.Options().buildContext.get(), traits, m_deepVisibilityOverflowCounterBuffer);

    m_deepVisibilityStatsBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodDeepVisibilityStats),
        true,
        false,
        true,
        true);
    m_deepVisibilityStatsBuffer->SetName(MakeVariantResourceName(traits, "Deep Visibility Stats Buffer"));
    PublishCLodResource<CLodDeepVisibilityStatsTag>(m_pipeline.Options().buildContext.get(), traits, m_deepVisibilityStatsBuffer);
}

void CLodAlphaVariant::InitializeAVBOITResources()
{
    if (m_pipeline.Type() != CLodExtensionType::AlphaBlend) {
        return;
    }

    const auto& traits = GetVariantTraits(m_pipeline.Type());

    m_AVBOITConfigBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodAVBOITConfig),
        true,
        false,
        false,
        false);
    m_AVBOITConfigBuffer->SetName(MakeVariantResourceName(traits, "AVBOIT Config Buffer"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITConfigBuffer);

    m_AVBOITOccupancyHistogramBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodAVBOITDefaultVirtualSliceCount,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_AVBOITOccupancyHistogramBuffer->SetName(MakeVariantResourceName(traits, "AVBOIT Occupancy Histogram"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITOccupancyHistogramBuffer);

    m_AVBOITDepthWarpLUTBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodAVBOITDepthWarpLUTResolution,
        sizeof(CLodAVBOITDepthWarpLUTEntry),
        true,
        false,
        false,
        false);
    m_AVBOITDepthWarpLUTBuffer->SetName(MakeVariantResourceName(traits, "AVBOIT Depth Warp LUT"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITDepthWarpLUTBuffer);

    m_AVBOITFitStateBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodAVBOITFitState),
        true,
        false,
        false,
        false);
    m_AVBOITFitStateBuffer->SetName(MakeVariantResourceName(traits, "AVBOIT Adaptive Fit State"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITFitStateBuffer);

    m_AVBOITEarlyDepthTileCommandsBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodAVBOITEarlyDepthTileIndirectCommand),
        true,
        false,
        false,
        true);
    m_AVBOITEarlyDepthTileCommandsBuffer->SetName(MakeVariantResourceName(traits, "AVBOIT Early Depth Tile Commands"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITEarlyDepthTileCommandsBuffer);

    m_AVBOITEarlyDepthTileCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(uint32_t),
        true,
        false,
        false,
        true);
    m_AVBOITEarlyDepthTileCountBuffer->SetName(MakeVariantResourceName(traits, "AVBOIT Early Depth Tile Count"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITEarlyDepthTileCountBuffer);

    m_AVBOITOccupancyTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITOccupancyDescription());
    m_AVBOITOccupancyTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Occupancy"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITOccupancyTexture);

    m_AVBOITCoverageTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITOccupancyDescription());
    m_AVBOITCoverageTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Coverage"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITCoverageTexture);

    m_AVBOITOccupancySliceMaskTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITOccupancySliceMaskDescription());
    m_AVBOITOccupancySliceMaskTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Occupancy Slice Mask"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITOccupancySliceMaskTexture);

    m_AVBOITExtinctionTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITExtinctionDescription());
    m_AVBOITExtinctionTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Extinction"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITExtinctionTexture);

    m_AVBOITChromaticExtinctionTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITChromaticExtinctionDescription());
    m_AVBOITChromaticExtinctionTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Chromatic Extinction"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITChromaticExtinctionTexture);

    m_AVBOITIntegratedTransmittanceTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITIntegratedTransmittanceDescription());
    m_AVBOITIntegratedTransmittanceTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Integrated Transmittance"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITIntegratedTransmittanceTexture);

    m_AVBOITZeroTransmittanceSliceTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITZeroTransmittanceSliceDescription());
    m_AVBOITZeroTransmittanceSliceTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Zero Transmittance Slice"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITZeroTransmittanceSliceTexture);

    m_AVBOITAccumulationTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITAccumulationDescription());
    m_AVBOITAccumulationTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Accumulation"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITAccumulationTexture);

    m_AVBOITNormalizationTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITNormalizationDescription());
    m_AVBOITNormalizationTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Normalization"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITNormalizationTexture);

    m_AVBOITShadingExtinctionTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITShadingExtinctionDescription());
    m_AVBOITShadingExtinctionTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Shading Extinction"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITShadingExtinctionTexture);

    m_AVBOITEarlyDepthTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITEarlyDepthDescription());
    m_AVBOITEarlyDepthTexture->SetName(MakeVariantResourceName(traits, "AVBOIT Early Depth"));
    PublishCLodResource(m_pipeline.Options().buildContext.get(), traits, m_AVBOITEarlyDepthTexture);
}

void CLodAlphaVariant::TagResourceUsages()
{
    auto tagBufferUsage = [](const std::shared_ptr<org::Buffer>& buffer, std::string_view usage) {
        if (buffer) {
            org::memory::SetResourceUsageHint(*buffer, std::string(usage));
        }
    };
    auto tagTextureUsage = [](const std::shared_ptr<org::PixelBuffer>& texture, std::string_view usage) {
        if (texture) {
            org::memory::SetResourceUsageHint(*texture, std::string(usage));
        }
    };

    tagBufferUsage(m_deepVisibilityNodesBuffer, "Cluster LOD deep visibility");
    tagBufferUsage(m_deepVisibilityCounterBuffer, "Cluster LOD deep visibility");
    tagBufferUsage(m_deepVisibilityOverflowCounterBuffer, "Cluster LOD deep visibility");
    tagBufferUsage(m_deepVisibilityStatsBuffer, "Cluster LOD deep visibility");
    tagBufferUsage(m_AVBOITConfigBuffer, "Cluster LOD AVBOIT");
    tagBufferUsage(m_AVBOITOccupancyHistogramBuffer, "Cluster LOD AVBOIT adaptive histogram");
    tagBufferUsage(m_AVBOITDepthWarpLUTBuffer, "Cluster LOD AVBOIT depth warp LUT");
    tagBufferUsage(m_AVBOITFitStateBuffer, "Cluster LOD AVBOIT adaptive fit state");
    tagBufferUsage(m_AVBOITEarlyDepthTileCommandsBuffer, "Cluster LOD AVBOIT early depth");
    tagBufferUsage(m_AVBOITEarlyDepthTileCountBuffer, "Cluster LOD AVBOIT early depth");
    tagTextureUsage(m_AVBOITOccupancyTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITCoverageTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITOccupancySliceMaskTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITExtinctionTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITChromaticExtinctionTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITIntegratedTransmittanceTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITZeroTransmittanceSliceTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITAccumulationTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITNormalizationTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITShadingExtinctionTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_AVBOITEarlyDepthTexture, "Cluster LOD AVBOIT early depth");
}

void CLodAlphaVariant::AppendSinglePassPasses(
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    const RenderPhase& renderPhase,
    bool useAVBOIT,
    bool useReyesForThisVariant,
    bool disableReyesTessellation,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    if (traits.type != CLodExtensionType::AlphaBlend) {
        return;
    }

    if (useAVBOIT) {
        outPasses.push_back(
            org::ExternalPassDesc::Render(
                MakeVariantPassName(traits, kTransparentExtinctionSetupPassName),
                std::make_shared<AVBOITSetupPass>(
                    m_AVBOITConfigBuffer,
                    m_AVBOITFitStateBuffer,
                    m_AVBOITDepthWarpLUTBuffer,
                    m_AVBOITOccupancyTexture,
                    m_AVBOITCoverageTexture,
                    m_AVBOITOccupancySliceMaskTexture,
                    m_AVBOITExtinctionTexture,
                    m_AVBOITChromaticExtinctionTexture,
                    m_AVBOITIntegratedTransmittanceTexture,
                    m_AVBOITZeroTransmittanceSliceTexture,
                    m_AVBOITAccumulationTexture,
                    m_AVBOITNormalizationTexture,
                    m_AVBOITShadingExtinctionTexture)));

        auto adaptiveFitPassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentExtinctionAdaptiveFitPassName),
            std::make_shared<AVBOITAdaptiveFitPass>(
                m_AVBOITConfigBuffer,
                m_AVBOITFitStateBuffer));
        adaptiveFitPassDesc.At(org::ExternalInsertPoint::After(
            MakeVariantPassName(traits, kTransparentExtinctionSetupPassName)));
        outPasses.push_back(std::move(adaptiveFitPassDesc));
    }
    else {
        outPasses.push_back(
            org::ExternalPassDesc::Render(
                MakeVariantPassName(traits, "ClearDeepVisibilityPass"),
                std::make_shared<ClearDeepVisibilityPass>(
                    m_deepVisibilityCounterBuffer,
                    m_deepVisibilityOverflowCounterBuffer,
                    m_deepVisibilityStatsBuffer)));

        if (useReyesForThisVariant) {
            outPasses.push_back(
                org::ExternalPassDesc::Compute(
                    MakeVariantPassName(traits, "ReyesPatchRasterPass1"),
                    std::make_shared<ReyesDeepVisibilityRasterizationPass>(
                        m_pipeline.Resources().m_visibleClustersBuffer,
                        m_pipeline.Resources().m_visibleClusterTransformIndicesBuffer,
                        m_pipeline.Resources().m_reyesDiceQueueBuffer,
                        m_pipeline.Resources().m_reyesDiceQueueCounterBuffer,
                        m_pipeline.Resources().m_reyesRasterWorkBuffer,
                        m_pipeline.Resources().m_reyesRasterWorkCounterBuffer,
                        m_pipeline.Resources().m_reyesTessTableConfigsBuffer,
                        m_pipeline.Resources().m_reyesTessTableVerticesBuffer,
                        m_pipeline.Resources().m_reyesTessTableTrianglesBuffer,
                        m_pipeline.Resources().m_reyesRasterWorkIndirectArgsBuffer,
                        m_pipeline.Resources().m_reyesTelemetryBufferPhase1,
                        m_deepVisibilityNodesBuffer,
                        m_deepVisibilityCounterBuffer,
                        m_deepVisibilityOverflowCounterBuffer,
                        slabGroup,
                        MakeVariantResourceName(traits, "Reyes Deep Visibility View Raster Info Buffer"),
                        CLodReyesPatchVisibilityIndexBase(m_pipeline.Resources().m_visibleClusterCapacity))));
        }
    }

    if (useAVBOIT) {
        ClusterRasterizationPassInputs occupancyPassInputs;
        occupancyPassInputs.clearGbuffer = false;
        occupancyPassInputs.wireframe = false;
        occupancyPassInputs.renderPhase = renderPhase;
        occupancyPassInputs.outputKind = CLodRasterOutputKind::AVBOITOccupancy;
        auto occupancyPassDesc = org::ExternalPassDesc::Render(
            MakeVariantPassName(traits, kTransparentExtinctionOccupancyPassName),
            std::make_shared<ClusterRasterizationPass>(
                occupancyPassInputs,
                m_pipeline.Resources().m_compactedVisibleClustersBuffer,
                m_pipeline.Resources().m_compactedVisibleClusterTransformIndicesBuffer,
                m_pipeline.Resources().m_rasterBucketsHistogramBuffer,
                m_pipeline.Resources().m_rasterBucketsIndirectArgsBuffer,
                m_pipeline.Resources().m_sortedToUnsortedMappingBuffer,
                nullptr,
                nullptr,
                nullptr,
                m_AVBOITConfigBuffer,
                m_AVBOITOccupancyTexture,
                nullptr,
                nullptr,
                nullptr,
                nullptr,
                nullptr,
                nullptr,
                nullptr,
                m_pipeline.Resources().m_visibleClustersBuffer,
                slabGroup,
                nullptr,
                nullptr,
                nullptr,
                m_AVBOITOccupancySliceMaskTexture));
        occupancyPassDesc.GeometryPass();
        occupancyPassDesc.At(org::ExternalInsertPoint::After(
            MakeVariantPassName(traits, kTransparentExtinctionAdaptiveFitPassName)));
        outPasses.push_back(std::move(occupancyPassDesc));

        auto occupancyHistogramPassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentExtinctionOccupancyHistogramPassName),
            std::make_shared<AVBOITOccupancyHistogramPass>(
                m_AVBOITConfigBuffer,
                m_AVBOITOccupancyTexture,
                m_AVBOITOccupancySliceMaskTexture,
                m_AVBOITOccupancyHistogramBuffer));
        occupancyHistogramPassDesc.At(org::ExternalInsertPoint::After(
            MakeVariantPassName(traits, kTransparentExtinctionOccupancyPassName)));
        outPasses.push_back(std::move(occupancyHistogramPassDesc));

        auto adaptiveFitUpdatePassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentExtinctionAdaptiveFitUpdatePassName),
            std::make_shared<AVBOITAdaptiveFitUpdatePass>(
                m_AVBOITConfigBuffer,
                m_AVBOITOccupancyHistogramBuffer,
                m_AVBOITFitStateBuffer));
        adaptiveFitUpdatePassDesc.At(org::ExternalInsertPoint::After(
            MakeVariantPassName(traits, kTransparentExtinctionOccupancyHistogramPassName)));
        outPasses.push_back(std::move(adaptiveFitUpdatePassDesc));

        auto depthWarpPassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentExtinctionDepthWarpPassName),
            std::make_shared<AVBOITDepthWarpPass>(
                m_AVBOITConfigBuffer,
                m_AVBOITOccupancyHistogramBuffer,
                m_AVBOITDepthWarpLUTBuffer));
        depthWarpPassDesc.At(org::ExternalInsertPoint::After(
            MakeVariantPassName(traits, kTransparentExtinctionAdaptiveFitUpdatePassName)));
        outPasses.push_back(std::move(depthWarpPassDesc));

        auto occupancyRemapPassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentExtinctionOccupancyRemapPassName),
            std::make_shared<AVBOITOccupancyRemapPass>(
                m_AVBOITConfigBuffer,
                m_AVBOITOccupancyTexture,
                m_AVBOITOccupancySliceMaskTexture,
                m_AVBOITDepthWarpLUTBuffer));
        occupancyRemapPassDesc.At(org::ExternalInsertPoint::After(
            MakeVariantPassName(traits, kTransparentExtinctionDepthWarpPassName)));
        outPasses.push_back(std::move(occupancyRemapPassDesc));

        auto sparseClearPassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentExtinctionSparseClearPassName),
            std::make_shared<AVBOITSparseClearPass>(
                m_AVBOITConfigBuffer,
                m_AVBOITOccupancyTexture,
                m_AVBOITOccupancySliceMaskTexture,
                m_AVBOITExtinctionTexture,
                m_AVBOITChromaticExtinctionTexture,
                m_AVBOITZeroTransmittanceSliceTexture));
        sparseClearPassDesc.At(org::ExternalInsertPoint::After(
            MakeVariantPassName(traits, kTransparentExtinctionOccupancyRemapPassName)));
        outPasses.push_back(std::move(sparseClearPassDesc));
    }

    ClusterRasterizationPassInputs rasterizePassInputs;
    rasterizePassInputs.clearGbuffer = false;
    rasterizePassInputs.wireframe = false;
    rasterizePassInputs.renderPhase = renderPhase;
    rasterizePassInputs.outputKind = useAVBOIT
        ? CLodRasterOutputKind::AVBOIT
        : traits.rasterOutputKind;
    auto rasterizeDeepVisibilityPassDesc = org::ExternalPassDesc::Render(
        MakeVariantPassName(
            traits,
            useAVBOIT
                ? kTransparentExtinctionCapturePassName
                : std::string_view("RasterizeClustersPass1")),
        std::make_shared<ClusterRasterizationPass>(
            rasterizePassInputs,
            m_pipeline.Resources().m_compactedVisibleClustersBuffer,
            m_pipeline.Resources().m_compactedVisibleClusterTransformIndicesBuffer,
            m_pipeline.Resources().m_rasterBucketsHistogramBuffer,
            m_pipeline.Resources().m_rasterBucketsIndirectArgsBuffer,
            m_pipeline.Resources().m_sortedToUnsortedMappingBuffer,
            useAVBOIT ? nullptr : m_deepVisibilityNodesBuffer,
            useAVBOIT ? nullptr : m_deepVisibilityCounterBuffer,
            useAVBOIT ? nullptr : m_deepVisibilityOverflowCounterBuffer,
            useAVBOIT ? m_AVBOITConfigBuffer : nullptr,
            useAVBOIT ? m_AVBOITOccupancyTexture : nullptr,
            useAVBOIT ? m_AVBOITExtinctionTexture : nullptr,
            useAVBOIT ? m_AVBOITChromaticExtinctionTexture : nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            useAVBOIT ? m_pipeline.Resources().m_visibleClustersBuffer : nullptr,
            slabGroup));
    rasterizeDeepVisibilityPassDesc.GeometryPass();
    outPasses.push_back(std::move(rasterizeDeepVisibilityPassDesc));

    AppendSinglePassResolveTail(
        traits,
        slabGroup,
        renderPhase,
        useAVBOIT,
        disableReyesTessellation,
        outPasses);
}

void CLodAlphaVariant::AppendSinglePassResolveTail(
    const CLodVariantTraits& traits,
    const std::shared_ptr<org::ResourceGroup>& slabGroup,
    const RenderPhase& renderPhase,
    bool useAVBOIT,
    bool disableReyesTessellation,
    std::vector<org::ExternalPassDesc>& outPasses)
{
    if (traits.type != CLodExtensionType::AlphaBlend) {
        return;
    }

    if (useAVBOIT) {
        auto integratePassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentTransmittanceIntegratePassName),
            std::make_shared<AVBOITIntegratePass>(
                m_AVBOITConfigBuffer,
                m_AVBOITFitStateBuffer,
                m_AVBOITOccupancyTexture,
                m_AVBOITCoverageTexture,
                m_AVBOITOccupancySliceMaskTexture,
                m_AVBOITExtinctionTexture,
                m_AVBOITChromaticExtinctionTexture,
                m_AVBOITIntegratedTransmittanceTexture,
                m_AVBOITZeroTransmittanceSliceTexture));
        integratePassDesc.At(MakeTransparentTailInsertPoint());
        outPasses.push_back(std::move(integratePassDesc));

        auto earlyDepthBuildPassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentVBOITEarlyDepthBuildPassName),
            std::make_shared<AVBOITEarlyDepthBuildPass>(
                m_AVBOITConfigBuffer,
                m_AVBOITZeroTransmittanceSliceTexture,
                m_AVBOITEarlyDepthTileCommandsBuffer,
                m_AVBOITEarlyDepthTileCountBuffer));
        {
            auto insertPoint = MakeTransparentTailInsertPoint();
            insertPoint.after.push_back(MakeVariantPassName(traits, kTransparentTransmittanceIntegratePassName));
            earlyDepthBuildPassDesc.At(std::move(insertPoint));
        }
        outPasses.push_back(std::move(earlyDepthBuildPassDesc));

        auto earlyDepthPassDesc = org::ExternalPassDesc::Render(
            MakeVariantPassName(traits, kTransparentVBOITEarlyDepthPassName),
            std::make_shared<AVBOITEarlyDepthPass>(
                m_AVBOITConfigBuffer,
                m_AVBOITEarlyDepthTileCommandsBuffer,
                m_AVBOITEarlyDepthTileCountBuffer,
                m_AVBOITEarlyDepthTexture));
        {
            auto insertPoint = MakeTransparentTailInsertPoint();
            insertPoint.after.push_back(MakeVariantPassName(traits, kTransparentVBOITEarlyDepthBuildPassName));
            earlyDepthPassDesc.At(std::move(insertPoint));
        }
        outPasses.push_back(std::move(earlyDepthPassDesc));

        ClusterRasterizationPassInputs shadePassInputs;
        shadePassInputs.clearGbuffer = false;
        shadePassInputs.wireframe = false;
        shadePassInputs.renderPhase = renderPhase;
        shadePassInputs.outputKind = CLodRasterOutputKind::AVBOITShading;
        auto shadePassDesc = org::ExternalPassDesc::Render(
            MakeVariantPassName(traits, kTransparentVBOITShadePassName),
            std::make_shared<ClusterRasterizationPass>(
                shadePassInputs,
                m_pipeline.Resources().m_compactedVisibleClustersBuffer,
                m_pipeline.Resources().m_compactedVisibleClusterTransformIndicesBuffer,
                m_pipeline.Resources().m_rasterBucketsHistogramBuffer,
                m_pipeline.Resources().m_rasterBucketsIndirectArgsBuffer,
                m_pipeline.Resources().m_sortedToUnsortedMappingBuffer,
                nullptr,
                nullptr,
                nullptr,
                m_AVBOITConfigBuffer,
                nullptr,
                nullptr,
                nullptr,
                m_AVBOITIntegratedTransmittanceTexture,
                m_AVBOITZeroTransmittanceSliceTexture,
                m_AVBOITAccumulationTexture,
                m_AVBOITNormalizationTexture,
                m_AVBOITShadingExtinctionTexture,
                m_pipeline.Resources().m_visibleClustersBuffer,
                slabGroup,
                nullptr,
                nullptr,
                nullptr,
                nullptr,
                m_AVBOITEarlyDepthTexture));
        shadePassDesc.GeometryPass();
        {
            auto insertPoint = MakeTransparentTailInsertPoint();
            insertPoint.after.push_back(MakeVariantPassName(traits, kTransparentVBOITEarlyDepthPassName));
            shadePassDesc.At(std::move(insertPoint));
        }
        outPasses.push_back(std::move(shadePassDesc));

        auto resolvePassDesc = org::ExternalPassDesc::Compute(
            MakeVariantPassName(traits, kTransparentVBOITResolvePassName),
            std::make_shared<AVBOITResolvePass>(
                m_AVBOITConfigBuffer,
                m_AVBOITAccumulationTexture,
                m_AVBOITNormalizationTexture,
                m_AVBOITShadingExtinctionTexture));
        {
            auto insertPoint = MakeTransparentCompositeInsertPoint();
            insertPoint.after.push_back(MakeVariantPassName(traits, kTransparentVBOITShadePassName));
            resolvePassDesc.At(std::move(insertPoint));
        }
        outPasses.push_back(std::move(resolvePassDesc));
        return;
    }

    auto resolveDeepVisibilityPassDesc = org::ExternalPassDesc::Compute(
        MakeVariantPassName(traits, "DeepVisibilityResolvePass"),
        std::make_shared<DeepVisibilityResolvePass>(
            m_pipeline.Resources().m_visibleClustersBuffer,
            disableReyesTessellation ? nullptr : m_pipeline.Resources().m_reyesDiceQueueBuffer,
            disableReyesTessellation ? nullptr : m_pipeline.Resources().m_reyesTessTableConfigsBuffer,
            disableReyesTessellation ? nullptr : m_pipeline.Resources().m_reyesTessTableVerticesBuffer,
            disableReyesTessellation ? nullptr : m_pipeline.Resources().m_reyesTessTableTrianglesBuffer,
            m_deepVisibilityNodesBuffer,
            m_deepVisibilityCounterBuffer,
            m_deepVisibilityOverflowCounterBuffer,
            m_deepVisibilityStatsBuffer,
            CLodReyesPatchVisibilityIndexBase(m_pipeline.Resources().m_visibleClusterCapacity)));
    resolveDeepVisibilityPassDesc.At(MakeTransparentCompositeInsertPoint());
    outPasses.push_back(std::move(resolveDeepVisibilityPassDesc));
}
