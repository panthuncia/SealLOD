#include "VirtualGeometry/GraphIntegration/CLodExtensionShared.h"
#include "Render/MemoryIntrospectionAPI.h"

#include <CLod/Runtime/CLodPhase.h>

#include <algorithm>
#include <array>
#include <stdexcept>

const CLodVariantTraits& GetVariantTraits(CLodExtensionType type)
{
    static const std::array<CLodVariantTraits, 4> kTraits = {{
        {
            CLodExtensionType::VisiblityBuffer,
            clod::CLodDiagnosticVariant::VisibilityBuffer,
            "CLodOpaque::",
            "CLod[Opaque] ",
            clod::kCLodOpaquePhase,
            CLodRasterOutputKind::VisibilityBuffer,
            CLodVariantTraits::ScheduleMode::TwoPassVisibility,
            true,
            true,
            true,
            true
        },
        {
            CLodExtensionType::AlphaBlend,
            clod::CLodDiagnosticVariant::AlphaBlend,
            "CLodAlpha::",
            "CLod[Alpha] ",
            clod::kCLodTransparentPhase,
            CLodRasterOutputKind::DeepVisibility,
            CLodVariantTraits::ScheduleMode::SinglePassDeepVisibility,
            false,
            false,
            false,
            true
        },
        {
            CLodExtensionType::Shadow,
            clod::CLodDiagnosticVariant::Shadow,
            "CLodShadow::",
            "CLod[Shadow] ",
            clod::kCLodShadowPhase,
            CLodRasterOutputKind::VirtualShadow,
            CLodVariantTraits::ScheduleMode::TwoPassVisibility,
            false,
            false,
            false,
            true
        },
        {
            // Selects clusters for the BVH. Nothing is rasterized from this list.
            CLodExtensionType::RayTracing,
            clod::CLodDiagnosticVariant::RayTracing,
            "CLodRayTracing::",
            "CLod[RayTracing] ",
            clod::kCLodOpaquePhase,
            CLodRasterOutputKind::VisibilityBuffer,
            CLodVariantTraits::ScheduleMode::SinglePassCullOnly,
            false,
            false,
            false,
            true
        },
    }};

    for (const auto& traits : kTraits) {
        if (traits.type == type) {
            return traits;
        }
    }

    throw std::runtime_error("Unknown CLod extension type.");
}

std::string MakeVariantPassName(const CLodVariantTraits& traits, std::string_view suffix)
{
    return std::string(traits.passPrefix) + std::string(suffix);
}

std::string MakeVariantResourceName(const CLodVariantTraits& traits, std::string_view suffix)
{
    return std::string(traits.resourcePrefix) + std::string(suffix);
}

std::string GetVariantTechniquePath(const CLodVariantTraits& traits, std::string_view passName)
{
    switch (traits.type) {
    case CLodExtensionType::VisiblityBuffer:
        if (passName.find("Reyes") != std::string_view::npos) {
            return "Primary Visibility::CLod::Reyes";
        }
        return "Primary Visibility::CLod";
    case CLodExtensionType::AlphaBlend:
        if (passName.find("Reyes") != std::string_view::npos) {
            return "Transparency::Deep Visibility::Reyes";
        }
        if (passName.find("TransparentVBOIT") != std::string_view::npos ||
            passName.find("TransparentExtinction") != std::string_view::npos) {
            return "Transparency::VBOIT";
        }
        if (passName.find("DeepVisibility") != std::string_view::npos ||
            passName.find("ClearDeepVisibility") != std::string_view::npos ||
            passName.find("RasterizeClustersPass") != std::string_view::npos) {
            return "Transparency::Deep Visibility";
        }
        return "Transparency::CLod";
    case CLodExtensionType::Shadow:
        if (passName.find("Reyes") != std::string_view::npos) {
            return "Shadows::Virtual Shadow Mapping::Reyes";
        }
        if (passName.find("VirtualShadowBlock") != std::string_view::npos) {
            return "Shadows::Virtual Shadow Mapping::Block Expansion";
        }
        return "Shadows::Virtual Shadow Mapping";
    default:
        return {};
    }
}

org::TextureDescription CreateCLodVisibilityBufferDescription(uint32_t width, uint32_t height)
{
    org::TextureDescription desc;
    desc.channels = 2;
    desc.format = rhi::Format::R32G32_UInt;
    desc.hasRTV = desc.hasSRV = desc.hasUAV = desc.hasNonShaderVisibleUAV = true;
    desc.allowAlias = true;
    desc.imageDimensions.emplace_back(width, height, 0, 0);
    return desc;
}

std::shared_ptr<org::PixelBuffer> CreateCLodVisibilityBuffer(uint32_t width, uint32_t height)
{
    auto visibilityBuffer = org::PixelBuffer::CreateSharedUnmaterialized(CreateCLodVisibilityBufferDescription(width, height));
    visibilityBuffer->SetName("Visibility Buffer");
    org::memory::SetResourceUsageHint(*visibilityBuffer, "Canonical surface visibility");
    return visibilityBuffer;
}

