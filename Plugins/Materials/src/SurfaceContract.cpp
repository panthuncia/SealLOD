#include <Materials/SurfaceContract.h>
#include <Materials/ClosureLighting.h>
#include <Materials/Materials.h>

#include <array>
#include <string>
#include <utility>

#include "Render/MemoryIntrospectionAPI.h"
#include "Render/PassBuilders.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/PixelBuffer.h"

namespace materials::surface {

namespace {

constexpr uint32_t kEval = kEvaluationWrite;
constexpr uint32_t kContrib = kContributorWrite;
constexpr uint32_t kLight = kLightingRead;

// The order is the creation order and the order of every declaration list built from it.
constexpr std::array kTargets{
    Target{ BaseColorOpacity, "SARP Surface Base Color + Opacity", Format::R8G8B8A8_UNorm, Group::V1, kEval | kContrib | kLight },
    Target{ NormalRoughness, "SARP Surface Normal + Roughness", Format::R16G16B16A16_Float, Group::V1, kEval | kContrib | kLight },
    Target{ SpecularAo, "SARP Surface Specular F0 + AO", Format::R8G8B8A8_UNorm, Group::V1, kEval | kContrib | kLight },
    Target{ Emissive, "SARP Surface Emissive", Format::R16G16B16A16_Float, Group::V1, kEval | kContrib | kLight },
    // Motion is written by evaluation and contributors; the deferred pass rewrites it for the sky (declared by that pass).
    Target{ Motion, "SARP Surface Motion", Format::R16G16_Float, Group::V1, kEval | kContrib },
    // Device depth is the visibility raster's output (CLod writes it), part of the contract but not of the material surface.
    Target{ DeviceDepth, "SARP Surface Device Depth", Format::R32_Float, Group::V1, 0u },
    Target{ Identity, "SARP Surface Identity", Format::R32G32_UInt, Group::V1, kEval | kContrib | kLight },
    // The payloads held the coat until layout 7 moved it into the record: part of the V1 contract, unused by the module.
    Target{ Payload0, "SARP Surface Payload 0", Format::R16G16B16A16_Float, Group::V1, 0u },
    Target{ Payload1, "SARP Surface Payload 1", Format::R16G16B16A16_Float, Group::V1, 0u },
    // The header, on every covered pixel (layout 7: simple, complex or domain; 0 = background).
    Target{ SlabHeader, "BR Surface Slab Header", Format::R32_UInt, Group::Slab, kEval | kContrib | kLight },
    // A complex pixel's record offset and the record pool (layout 7); contributors write only simple and domain pixels.
    Target{ RecordOffset, "Materials Surface Record Offset", Format::R32_UInt, Group::Slab, kEval | kLight },
    Target{ RecordPool, "Materials Surface Record Pool", Format::PoolWords, Group::Slab, kEval | kLight },
    Target{ RecordCursor, "Materials Surface Record Cursor", Format::Counter, Group::Slab, kEval },
    // SARPSurfaceRecordV1, one per pixel.
    Target{ Records, "SARP Surface Records", Format::Structured, Group::V1, kEval | kContrib | kLight },
};

rhi::Format ToRhi(Format format)
{
    switch (format) {
    case Format::R8G8B8A8_UNorm: return rhi::Format::R8G8B8A8_UNorm;
    case Format::R16G16B16A16_Float: return rhi::Format::R16G16B16A16_Float;
    case Format::R16G16_Float: return rhi::Format::R16G16_Float;
    case Format::R32_Float: return rhi::Format::R32_Float;
    case Format::R32_UInt: return rhi::Format::R32_UInt;
    case Format::R32G32_UInt: return rhi::Format::R32G32_UInt;
    case Format::R32G32B32A32_UInt: return rhi::Format::R32G32B32A32_UInt;
    case Format::Structured:
    case Format::PoolWords:
    case Format::Counter: break;
    }
    return rhi::Format::Unknown;
}

constexpr std::string_view kUsageHint = "SARP canonical surface contract v1";

} // namespace

std::span<const Target> Targets()
{
    return kTargets;
}

std::vector<std::string_view> TargetNames(uint32_t uses)
{
    std::vector<std::string_view> names;
    for (const Target& target : kTargets) {
        if ((target.uses & uses) == uses) names.push_back(target.name);
    }
    return names;
}

void CreateTargets(uint32_t width, uint32_t height, const ResourceSink& sink)
{
    const org::ImageDimensions dimensions{ width, height, 0, 0 };
    for (const Target& target : kTargets) {
        if (target.format == Format::Structured) {
            auto records = org::Buffer::CreateUnmaterializedStructuredBuffer(width * height, kRecordStride, true, false, false,
                rhi::HeapType::DeviceLocal);
            records->SetAllowAlias(true);
            records->SetName(std::string(target.debugName));
            org::memory::SetResourceUsageHint(*records, std::string(kUsageHint));
            sink(target.name, std::move(records));
            continue;
        }
        if (target.format == Format::PoolWords || target.format == Format::Counter) {
            const uint32_t words = target.format == Format::PoolWords ? width * height * kRecordPoolWordsPerPixel : kRecordCursorWords;
            auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(words, sizeof(uint32_t), true, false, false, rhi::HeapType::DeviceLocal);
            buffer->SetAllowAlias(true);
            buffer->SetName(std::string(target.debugName));
            org::memory::SetResourceUsageHint(*buffer, std::string(kUsageHint));
            sink(target.name, std::move(buffer));
            continue;
        }
        const rhi::Format format = ToRhi(target.format);
        org::TextureDescription desc;
        desc.channels = 4;
        desc.format = format;
        desc.hasRTV = true;
        desc.rtvFormat = format;
        desc.hasSRV = true;
        desc.srvFormat = format;
        desc.hasUAV = true;
        desc.uavFormat = format;
        desc.hasNonShaderVisibleUAV = true;
        desc.allowAlias = true;
        desc.imageDimensions.push_back(dimensions);
        auto texture = org::PixelBuffer::CreateSharedUnmaterialized(desc);
        texture->SetName(std::string(target.debugName));
        org::memory::SetResourceUsageHint(*texture, std::string(kUsageHint));
        sink(target.name, std::move(texture));
    }
}

std::vector<org::modules::ShaderInterfaceResource> WriteInterfaceResources()
{
    std::vector<org::modules::ShaderInterfaceResource> resources;
    for (const std::string_view name : TargetNames(kContributorWrite)) {
        org::modules::ShaderInterfaceResource resource;
        resource.name = std::string(name);
        resource.access = org::modules::ShaderInterfaceAccess::UnorderedAccess;
        resources.push_back(std::move(resource));
    }
    return resources;
}

void RegisterShaderInterfaces(org::modules::IShaderInterfaceService& service, std::string_view include)
{
    org::modules::ShaderInterface surfaceWrite;
    surfaceWrite.id = std::string(kWriteInterface);
    surfaceWrite.include = std::string(include);
    surfaceWrite.resources = WriteInterfaceResources();
    service.RegisterInterface(std::move(surfaceWrite));
}

} // namespace materials::surface

namespace materials {

namespace {
constexpr std::array<std::string_view, 4> kClosureTables{ res::Slab::GgxAlbedo, res::Slab::FonAlbedo, res::Slab::SpecularMoments,
    res::Slab::FuzzTable };
}

std::span<const std::string_view> ClosureTableNames()
{
    return kClosureTables;
}

std::span<const std::string_view> ClosureMaterialRowNames()
{
    static constexpr std::array<std::string_view, 1> kRows{ res::Rows::Slab };
    return kRows;
}

void DeclareClosureLighting(org::RenderPassBuilder& builder, const ClosureLightingUse& use)
{
    for (const std::string_view table : kClosureTables) builder.ShaderResource(table);
    if (use.surface) {
        for (const std::string_view plane : surface::TargetNames(surface::kLightingRead)) builder.ShaderResource(plane);
    } else {
        for (const std::string_view row : ClosureMaterialRowNames()) builder.ShaderResource(row);
    }
}

} // namespace materials
