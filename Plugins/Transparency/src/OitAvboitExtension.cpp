#include <OIT/OitAvboitExtension.h>

#include <algorithm>
#include <string>
#include <stdexcept>
#include <string_view>

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>

#include <OIT/OitAnchors.h>
#include <OIT/OitResourceNames.h>
#include <OIT/OitAvboitTypes.h>
#include "AVBOIT/AVBOITAdaptiveFitPass.h"
#include "AVBOIT/AVBOITAdaptiveFitUpdatePass.h"
#include "AVBOIT/AVBOITDepthWarpPass.h"
#include "AVBOIT/AVBOITEarlyDepthBuildPass.h"
#include "AVBOIT/AVBOITEarlyDepthPass.h"
#include "AVBOIT/AVBOITIntegratePass.h"
#include "AVBOIT/AVBOITOccupancyHistogramPass.h"
#include "AVBOIT/AVBOITOccupancyRemapPass.h"
#include "AVBOIT/AVBOITResolvePass.h"
#include "AVBOIT/AVBOITSetupPass.h"
#include "AVBOIT/AVBOITSparseClearPass.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

namespace {

// A structured buffer the graph may alias while it is unused: only one with unordered-access writes, since a buffer populated
// by an upload before its first read gives the aliasing planner no write to initialize it with.
std::shared_ptr<org::Buffer> CreateAliasedUnmaterializedStructuredBuffer(
    uint32_t numElements,
    uint32_t elementSize,
    bool unorderedAccess = true,
    bool unorderedAccessCounter = false,
    bool createNonShaderVisibleUAV = false,
    bool allowAlias = true)
{
    auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(
        numElements, elementSize, unorderedAccess, unorderedAccessCounter, createNonShaderVisibleUAV, rhi::HeapType::DeviceLocal);
    buffer->SetAllowAlias(allowAlias && unorderedAccess);
    return buffer;
}

constexpr std::string_view kSetupPassName = "Oit::TransparentExtinctionSetupPass";
constexpr std::string_view kAdaptiveFitPassName = oit::kOccupancyBegin;
constexpr std::string_view kOccupancyHistogramPassName = oit::kOccupancyEnd;
constexpr std::string_view kAdaptiveFitUpdatePassName = "Oit::TransparentExtinctionAdaptiveFitUpdatePass";
constexpr std::string_view kDepthWarpPassName = "Oit::TransparentExtinctionDepthWarpPass";
constexpr std::string_view kOccupancyRemapPassName = "Oit::TransparentExtinctionOccupancyRemapPass";
constexpr std::string_view kSparseClearPassName = oit::kCaptureBegin;
constexpr std::string_view kIntegratePassName = oit::kCaptureEnd;
constexpr std::string_view kEarlyDepthBuildPassName = "Oit::TransparentVBOITEarlyDepthBuildPass";
constexpr std::string_view kEarlyDepthPassName = oit::kShadeBegin;
constexpr std::string_view kResolvePassName = oit::kShadeEnd;
constexpr std::string_view kTechniquePath = "Transparency::VBOIT";

DirectX::XMUINT2 GetAVBOITLowResolution(const DirectX::XMUINT2& renderResolution)
{
    const uint32_t downsampleFactor = (std::max)(1u, CLodAVBOITDefaultDownsampleFactor);
    return {
        (std::max)(1u, (renderResolution.x + downsampleFactor - 1u) / downsampleFactor),
        (std::max)(1u, (renderResolution.y + downsampleFactor - 1u) / downsampleFactor)
    };
}

org::TextureDescription CreateAVBOITOccupancyDescription(const DirectX::XMUINT2& renderResolution)
{
    org::TextureDescription desc;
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

org::TextureDescription CreateAVBOITSliceVolumeDescription(const DirectX::XMUINT2& renderResolution)
{
    org::TextureDescription desc = CreateAVBOITOccupancyDescription(renderResolution);
    desc.isArray = true;
    desc.arraySize = CLodAVBOITDefaultSliceCount;
    return desc;
}

org::TextureDescription CreateAVBOITExtinctionDescription(const DirectX::XMUINT2& renderResolution)
{
    org::TextureDescription desc = CreateAVBOITSliceVolumeDescription(renderResolution);
    desc.format = rhi::Format::R32_UInt;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.uavFormat = rhi::Format::R32_UInt;
    return desc;
}

org::TextureDescription CreateAVBOITChromaticExtinctionDescription(const DirectX::XMUINT2& renderResolution)
{
    org::TextureDescription desc = CreateAVBOITSliceVolumeDescription(renderResolution);
    desc.channels = 1;
    desc.arraySize = CLodAVBOITDefaultSliceCount * 3u;
    desc.format = rhi::Format::R32_UInt;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.uavFormat = rhi::Format::R32_UInt;
    return desc;
}

org::TextureDescription CreateAVBOITIntegratedTransmittanceDescription(const DirectX::XMUINT2& renderResolution)
{
    org::TextureDescription desc = CreateAVBOITSliceVolumeDescription(renderResolution);
    desc.channels = 4;
    desc.format = rhi::Format::R16G16B16A16_Float;
    desc.srvFormat = rhi::Format::R16G16B16A16_Float;
    desc.uavFormat = rhi::Format::R16G16B16A16_Float;
    return desc;
}

org::TextureDescription CreateAVBOITZeroTransmittanceSliceDescription(const DirectX::XMUINT2& renderResolution)
{
    org::TextureDescription desc = CreateAVBOITOccupancyDescription(renderResolution);
    desc.format = rhi::Format::R32_UInt;
    desc.srvFormat = rhi::Format::R32_UInt;
    desc.uavFormat = rhi::Format::R32_UInt;
    return desc;
}

org::TextureDescription CreateAVBOITOccupancySliceMaskDescription(const DirectX::XMUINT2& renderResolution)
{
    return CreateAVBOITZeroTransmittanceSliceDescription(renderResolution);
}

org::TextureDescription CreateAVBOITAccumulationDescription(const DirectX::XMUINT2& renderResolution)
{
    org::TextureDescription desc;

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

org::TextureDescription CreateAVBOITNormalizationDescription(const DirectX::XMUINT2& renderResolution)
{
    return CreateAVBOITAccumulationDescription(renderResolution);
}

org::TextureDescription CreateAVBOITShadingExtinctionDescription(const DirectX::XMUINT2& renderResolution)
{
    return CreateAVBOITAccumulationDescription(renderResolution);
}

org::TextureDescription CreateAVBOITEarlyDepthDescription(const DirectX::XMUINT2& renderResolution)
{
    org::TextureDescription desc;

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

// The host's insert point, also after the given pass of this extension.
org::ExternalInsertPoint AlsoAfter(org::ExternalInsertPoint insertPoint, std::string_view passName)
{
    insertPoint.after.push_back(std::string(passName));
    return insertPoint;
}

} // namespace

namespace oit {

OitAvboitExtension::OitAvboitExtension(OitAvboitOptions options)
    : m_options(std::move(options))
{
    m_pipelines = m_options.host ? m_options.host->GetService<org::modules::IModulePipelineService>() : nullptr;
    if (!m_pipelines) {
        throw std::logic_error("OitAvboitExtension needs a module host with an IModulePipelineService (OitAvboitOptions::host)");
    }
    if (m_options.renderSize) {
        m_renderSize = m_options.renderSize();
    }
    InitializeResources();
    TagResourceUsages();
}

OitAvboitExtension::~OitAvboitExtension() = default;

void OitAvboitExtension::InitializeResources()
{
    const auto publish = [this](const std::shared_ptr<org::Resource>& resource) {
        if (m_options.publishDiagnostic && resource) {
            m_options.publishDiagnostic(resource);
        }
    };

    m_configBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodAVBOITConfig),
        true,
        false,
        false,
        false);
    m_configBuffer->SetName(std::string("AVBOIT Config Buffer"));
    publish(m_configBuffer);

    m_occupancyHistogramBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodAVBOITDefaultVirtualSliceCount,
        sizeof(uint32_t),
        true,
        false,
        false,
        false);
    m_occupancyHistogramBuffer->SetName(std::string("AVBOIT Occupancy Histogram"));
    publish(m_occupancyHistogramBuffer);

    m_depthWarpLUTBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        CLodAVBOITDepthWarpLUTResolution,
        sizeof(CLodAVBOITDepthWarpLUTEntry),
        true,
        false,
        false,
        false);
    m_depthWarpLUTBuffer->SetName(std::string("AVBOIT Depth Warp LUT"));
    publish(m_depthWarpLUTBuffer);

    m_fitStateBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodAVBOITFitState),
        true,
        false,
        false,
        false);
    m_fitStateBuffer->SetName(std::string("AVBOIT Adaptive Fit State"));
    publish(m_fitStateBuffer);

    m_earlyDepthTileCommandsBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(CLodAVBOITEarlyDepthTileIndirectCommand),
        true,
        false,
        false,
        true);
    m_earlyDepthTileCommandsBuffer->SetName(std::string("AVBOIT Early Depth Tile Commands"));
    publish(m_earlyDepthTileCommandsBuffer);

    m_earlyDepthTileCountBuffer = CreateAliasedUnmaterializedStructuredBuffer(
        1,
        sizeof(uint32_t),
        true,
        false,
        false,
        true);
    m_earlyDepthTileCountBuffer->SetName(std::string("AVBOIT Early Depth Tile Count"));
    publish(m_earlyDepthTileCountBuffer);

    m_occupancyTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITOccupancyDescription(m_renderSize));
    m_occupancyTexture->SetName(std::string("AVBOIT Occupancy"));
    publish(m_occupancyTexture);

    m_coverageTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITOccupancyDescription(m_renderSize));
    m_coverageTexture->SetName(std::string("AVBOIT Coverage"));
    publish(m_coverageTexture);

    m_occupancySliceMaskTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITOccupancySliceMaskDescription(m_renderSize));
    m_occupancySliceMaskTexture->SetName(std::string("AVBOIT Occupancy Slice Mask"));
    publish(m_occupancySliceMaskTexture);

    m_extinctionTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITExtinctionDescription(m_renderSize));
    m_extinctionTexture->SetName(std::string("AVBOIT Extinction"));
    publish(m_extinctionTexture);

    m_chromaticExtinctionTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITChromaticExtinctionDescription(m_renderSize));
    m_chromaticExtinctionTexture->SetName(std::string("AVBOIT Chromatic Extinction"));
    publish(m_chromaticExtinctionTexture);

    m_integratedTransmittanceTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITIntegratedTransmittanceDescription(m_renderSize));
    m_integratedTransmittanceTexture->SetName(std::string("AVBOIT Integrated Transmittance"));
    publish(m_integratedTransmittanceTexture);

    m_zeroTransmittanceSliceTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITZeroTransmittanceSliceDescription(m_renderSize));
    m_zeroTransmittanceSliceTexture->SetName(std::string("AVBOIT Zero Transmittance Slice"));
    publish(m_zeroTransmittanceSliceTexture);

    m_accumulationTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITAccumulationDescription(m_renderSize));
    m_accumulationTexture->SetName(std::string("AVBOIT Accumulation"));
    publish(m_accumulationTexture);

    m_normalizationTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITNormalizationDescription(m_renderSize));
    m_normalizationTexture->SetName(std::string("AVBOIT Normalization"));
    publish(m_normalizationTexture);

    m_shadingExtinctionTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITShadingExtinctionDescription(m_renderSize));
    m_shadingExtinctionTexture->SetName(std::string("AVBOIT Shading Extinction"));
    publish(m_shadingExtinctionTexture);

    m_earlyDepthTexture = org::PixelBuffer::CreateSharedUnmaterialized(CreateAVBOITEarlyDepthDescription(m_renderSize));
    m_earlyDepthTexture->SetName(std::string("AVBOIT Early Depth"));
    publish(m_earlyDepthTexture);
}

void OitAvboitExtension::TagResourceUsages()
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

    tagBufferUsage(m_configBuffer, "Cluster LOD AVBOIT");
    tagBufferUsage(m_occupancyHistogramBuffer, "Cluster LOD AVBOIT adaptive histogram");
    tagBufferUsage(m_depthWarpLUTBuffer, "Cluster LOD AVBOIT depth warp LUT");
    tagBufferUsage(m_fitStateBuffer, "Cluster LOD AVBOIT adaptive fit state");
    tagBufferUsage(m_earlyDepthTileCommandsBuffer, "Cluster LOD AVBOIT early depth");
    tagBufferUsage(m_earlyDepthTileCountBuffer, "Cluster LOD AVBOIT early depth");
    tagTextureUsage(m_occupancyTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_coverageTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_occupancySliceMaskTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_extinctionTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_chromaticExtinctionTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_integratedTransmittanceTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_zeroTransmittanceSliceTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_accumulationTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_normalizationTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_shadingExtinctionTexture, "Cluster LOD AVBOIT");
    tagTextureUsage(m_earlyDepthTexture, "Cluster LOD AVBOIT early depth");
}

void OitAvboitExtension::PrepareForBuild(org::RenderGraph& rg)
{
    rg.RegisterProvider(this);
}

std::shared_ptr<org::Resource> OitAvboitExtension::ProvideResource(org::ResourceIdentifier const& key)
{
    if (key == oit::res::Config) return m_configBuffer;
    if (key == oit::res::OccupancyHistogram) return m_occupancyHistogramBuffer;
    if (key == oit::res::DepthWarpLUT) return m_depthWarpLUTBuffer;
    if (key == oit::res::FitState) return m_fitStateBuffer;
    if (key == oit::res::EarlyDepthTileCommands) return m_earlyDepthTileCommandsBuffer;
    if (key == oit::res::EarlyDepthTileCount) return m_earlyDepthTileCountBuffer;
    if (key == oit::res::Occupancy) return m_occupancyTexture;
    if (key == oit::res::Coverage) return m_coverageTexture;
    if (key == oit::res::OccupancySliceMask) return m_occupancySliceMaskTexture;
    if (key == oit::res::Extinction) return m_extinctionTexture;
    if (key == oit::res::ChromaticExtinction) return m_chromaticExtinctionTexture;
    if (key == oit::res::IntegratedTransmittance) return m_integratedTransmittanceTexture;
    if (key == oit::res::ZeroTransmittanceSlice) return m_zeroTransmittanceSliceTexture;
    if (key == oit::res::Accumulation) return m_accumulationTexture;
    if (key == oit::res::Normalization) return m_normalizationTexture;
    if (key == oit::res::ShadingExtinction) return m_shadingExtinctionTexture;
    if (key == oit::res::EarlyDepth) return m_earlyDepthTexture;
    return nullptr;
}

std::vector<org::ResourceIdentifier> OitAvboitExtension::GetSupportedKeys()
{
    return {
        oit::res::Config, oit::res::OccupancyHistogram, oit::res::DepthWarpLUT, oit::res::FitState,
        oit::res::EarlyDepthTileCommands, oit::res::EarlyDepthTileCount, oit::res::Occupancy, oit::res::Coverage,
        oit::res::OccupancySliceMask, oit::res::Extinction, oit::res::ChromaticExtinction, oit::res::IntegratedTransmittance,
        oit::res::ZeroTransmittanceSlice, oit::res::Accumulation, oit::res::Normalization, oit::res::ShadingExtinction,
        oit::res::EarlyDepth,
    };
}

void OitAvboitExtension::GatherStructuralPasses(org::RenderGraph&, std::vector<org::ExternalPassDesc>& outPasses)
{
    if (!m_options.enabled || !m_options.enabled()) {
        return;
    }
    const size_t firstPass = outPasses.size();

    outPasses.push_back(org::ExternalPassDesc::Render(
        std::string(kSetupPassName),
        std::make_shared<AVBOITSetupPass>(
            m_options.primaryViewDepthRange,
            m_configBuffer,
            m_fitStateBuffer,
            m_depthWarpLUTBuffer,
            m_occupancyTexture,
            m_coverageTexture,
            m_occupancySliceMaskTexture,
            m_extinctionTexture,
            m_chromaticExtinctionTexture,
            m_integratedTransmittanceTexture,
            m_zeroTransmittanceSliceTexture,
            m_accumulationTexture,
            m_normalizationTexture,
            m_shadingExtinctionTexture)));

    auto adaptiveFitPassDesc = org::ExternalPassDesc::Compute(
        std::string(kAdaptiveFitPassName),
        std::make_shared<AVBOITAdaptiveFitPass>(*m_pipelines, m_configBuffer, m_fitStateBuffer));
    adaptiveFitPassDesc.At(org::ExternalInsertPoint::After(std::string(kSetupPassName)));
    outPasses.push_back(std::move(adaptiveFitPassDesc));

    // The provider's occupancy raster: between the adaptive fit and the histogram.

    outPasses.push_back(org::ExternalPassDesc::Compute(
        std::string(kOccupancyHistogramPassName),
        std::make_shared<AVBOITOccupancyHistogramPass>(
            *m_pipelines,
            m_configBuffer, m_occupancyTexture, m_occupancySliceMaskTexture, m_occupancyHistogramBuffer)));

    auto adaptiveFitUpdatePassDesc = org::ExternalPassDesc::Compute(
        std::string(kAdaptiveFitUpdatePassName),
        std::make_shared<AVBOITAdaptiveFitUpdatePass>(*m_pipelines, m_configBuffer, m_occupancyHistogramBuffer, m_fitStateBuffer));
    adaptiveFitUpdatePassDesc.At(org::ExternalInsertPoint::After(std::string(kOccupancyHistogramPassName)));
    outPasses.push_back(std::move(adaptiveFitUpdatePassDesc));

    auto depthWarpPassDesc = org::ExternalPassDesc::Compute(
        std::string(kDepthWarpPassName),
        std::make_shared<AVBOITDepthWarpPass>(*m_pipelines, m_configBuffer, m_occupancyHistogramBuffer, m_depthWarpLUTBuffer));
    depthWarpPassDesc.At(org::ExternalInsertPoint::After(std::string(kAdaptiveFitUpdatePassName)));
    outPasses.push_back(std::move(depthWarpPassDesc));

    auto occupancyRemapPassDesc = org::ExternalPassDesc::Compute(
        std::string(kOccupancyRemapPassName),
        std::make_shared<AVBOITOccupancyRemapPass>(
            *m_pipelines,
            m_configBuffer, m_occupancyTexture, m_occupancySliceMaskTexture, m_depthWarpLUTBuffer));
    occupancyRemapPassDesc.At(org::ExternalInsertPoint::After(std::string(kDepthWarpPassName)));
    outPasses.push_back(std::move(occupancyRemapPassDesc));

    auto sparseClearPassDesc = org::ExternalPassDesc::Compute(
        std::string(kSparseClearPassName),
        std::make_shared<AVBOITSparseClearPass>(
            *m_pipelines,
            m_configBuffer,
            m_occupancyTexture,
            m_occupancySliceMaskTexture,
            m_extinctionTexture,
            m_chromaticExtinctionTexture,
            m_zeroTransmittanceSliceTexture));
    sparseClearPassDesc.At(org::ExternalInsertPoint::After(std::string(kOccupancyRemapPassName)));
    outPasses.push_back(std::move(sparseClearPassDesc));

    // The provider's capture raster: between the sparse clear and the integration.

    auto integratePassDesc = org::ExternalPassDesc::Compute(
        std::string(kIntegratePassName),
        std::make_shared<AVBOITIntegratePass>(
            *m_pipelines,
            m_configBuffer,
            m_fitStateBuffer,
            m_occupancyTexture,
            m_coverageTexture,
            m_occupancySliceMaskTexture,
            m_extinctionTexture,
            m_chromaticExtinctionTexture,
            m_integratedTransmittanceTexture,
            m_zeroTransmittanceSliceTexture));
    integratePassDesc.At(m_options.tailInsertPoint);
    outPasses.push_back(std::move(integratePassDesc));

    auto earlyDepthBuildPassDesc = org::ExternalPassDesc::Compute(
        std::string(kEarlyDepthBuildPassName),
        std::make_shared<AVBOITEarlyDepthBuildPass>(
            *m_pipelines,
            m_configBuffer, m_zeroTransmittanceSliceTexture, m_earlyDepthTileCommandsBuffer, m_earlyDepthTileCountBuffer));
    earlyDepthBuildPassDesc.At(AlsoAfter(m_options.tailInsertPoint, kIntegratePassName));
    outPasses.push_back(std::move(earlyDepthBuildPassDesc));

    auto earlyDepthPassDesc = org::ExternalPassDesc::Render(
        std::string(kEarlyDepthPassName),
        std::make_shared<AVBOITEarlyDepthPass>(
            *m_pipelines,
            m_configBuffer, m_earlyDepthTileCommandsBuffer, m_earlyDepthTileCountBuffer, m_earlyDepthTexture));
    earlyDepthPassDesc.At(AlsoAfter(m_options.tailInsertPoint, kEarlyDepthBuildPassName));
    outPasses.push_back(std::move(earlyDepthPassDesc));

    // The provider's shading raster: between the early depth and the resolve.

    auto resolvePassDesc = org::ExternalPassDesc::Compute(
        std::string(kResolvePassName),
        std::make_shared<AVBOITResolvePass>(
            *m_pipelines,
            m_configBuffer, m_accumulationTexture, m_normalizationTexture, m_shadingExtinctionTexture));
    resolvePassDesc.At(m_options.compositeInsertPoint);
    outPasses.push_back(std::move(resolvePassDesc));

    for (size_t passIndex = firstPass; passIndex < outPasses.size(); ++passIndex) {
        outPasses[passIndex].Technique(std::string(kTechniquePath));
    }
}

} // namespace oit
