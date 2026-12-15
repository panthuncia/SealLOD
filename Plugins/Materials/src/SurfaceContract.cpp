#include <Materials/SurfaceContract.h>
#include <Materials/ClosureLighting.h>
#include <Materials/Materials.h>

#include <array>
#include <mutex>
#include <stdexcept>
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
constexpr uint32_t kRecords = kContributorRecordWrite;

// The order is the creation order and the order of every declaration list built from it.
constexpr std::array kTargets{
    Target{ "Materials Surface Base Color + Opacity", Format::R8G8B8A8_UNorm, Group::V1, kEval | kContrib | kLight, plane::BaseColorOpacity },
    Target{ "Materials Surface Normal + Roughness", Format::R16G16B16A16_Float, Group::V1, kEval | kContrib | kLight, plane::NormalRoughness },
    Target{ "Materials Surface Specular F0 + AO", Format::R8G8B8A8_UNorm, Group::V1, kEval | kContrib | kLight, plane::SpecularAo },
    Target{ "Materials Surface Emissive", Format::R16G16B16A16_Float, Group::V1, kEval | kContrib | kLight, plane::Emissive },
    // Motion is written by evaluation and contributors; the deferred pass rewrites it for the sky (declared by that pass).
    Target{ "Materials Surface Motion", Format::R16G16_Float, Group::V1, kEval | kContrib, plane::Motion },
    // Device depth is the visibility raster's output (CLod writes it), part of the contract but not of the material surface.
    Target{ "Materials Surface Device Depth", Format::R32_Float, Group::V1, 0u, plane::DeviceDepth },
    // The host's identity (its hook writes it; SurfaceContract.h).
    Target{ "Materials Surface Identity", Format::R32G32_UInt, Group::V1, kEval | kContrib | kLight, plane::Identity },
    // The header, on every covered pixel (layout 7: simple, complex or domain; 0 = background).
    Target{ "Materials Surface Slab Header", Format::R32_UInt, Group::Slab, kEval | kContrib | kLight, plane::SlabHeader },
    // A complex pixel's record offset and the record pool (layout 7); a contributor writes them through
    // materials.surface.write.records only (kRecordWriteInterface, OP8.4).
    Target{ "Materials Surface Record Offset", Format::R32_UInt, Group::Slab, kEval | kLight | kRecords, plane::RecordOffset },
    Target{ "Materials Surface Record Pool", Format::PoolWords, Group::Slab, kEval | kLight | kRecords, plane::RecordPool },
    Target{ "Materials Surface Record Cursor", Format::Counter, Group::Slab, kEval | kRecords, plane::RecordCursor },
    // The host's identity records, one per pixel.
    Target{ "Materials Surface Records", Format::Structured, Group::V1, kEval | kContrib | kLight, plane::Records },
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

constexpr std::string_view kUsageHint = "Materials canonical surface";

struct HostNames {
    std::mutex mutex;
    HostNaming naming;
};
HostNames& HostNamesState()
{
    static HostNames state;
    return state;
}

} // namespace

std::span<const Target> Targets()
{
    return kTargets;
}

const Target& TargetOf(std::string_view exportPlane)
{
    for (const Target& target : kTargets)
        if (target.exportPlane == exportPlane) return target;
    throw std::invalid_argument("materials::surface: no plane '" + std::string(exportPlane) + "'");
}

std::string ExportName(std::string_view classification, bool primary, const Target& target)
{
    std::string name = "Materials::";
    if (!primary) name.append(classification).append("::");
    return name.append("Surface::").append(target.exportPlane);
}

std::string ExportName(std::string_view exportPlane)
{
    return ExportName({}, true, TargetOf(exportPlane));
}

void SetHostNames(HostNaming naming)
{
    HostNames& state = HostNamesState();
    std::scoped_lock lock(state.mutex);
    state.naming = std::move(naming);
}

std::string HostName(const Target& target)
{
    HostNames& state = HostNamesState();
    std::scoped_lock lock(state.mutex);
    return state.naming ? state.naming(target) : ExportName({}, true, target);
}

std::vector<std::string> TargetNames(uint32_t uses)
{
    std::vector<std::string> names;
    for (const Target& target : kTargets) {
        if ((target.uses & uses) == uses) names.push_back(HostName(target));
    }
    return names;
}

void CreateTargets(uint32_t width, uint32_t height, uint32_t recordStride, const ResourceSink& sink)
{
    const org::ImageDimensions dimensions{ width, height, 0, 0 };
    for (const Target& target : kTargets) {
        if (target.format == Format::Structured) {
            auto records = org::Buffer::CreateUnmaterializedStructuredBuffer(width * height, recordStride, true, false, false,
                rhi::HeapType::DeviceLocal);
            records->SetAllowAlias(true);
            records->SetName(std::string(target.debugName));
            org::memory::SetResourceUsageHint(*records, std::string(kUsageHint));
            sink(target, std::move(records));
            continue;
        }
        // The record pool and its cursor are the host's, kept across frames (content-sized: SurfaceContract.h).
        if (target.format == Format::PoolWords || target.format == Format::Counter) continue;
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
        sink(target, std::move(texture));
    }
}

namespace {

std::vector<org::modules::ShaderInterfaceResource> UnorderedAccessTo(uint32_t uses)
{
    std::vector<org::modules::ShaderInterfaceResource> resources;
    for (std::string& name : TargetNames(uses)) {
        org::modules::ShaderInterfaceResource resource;
        resource.name = std::move(name);
        resource.access = org::modules::ShaderInterfaceAccess::UnorderedAccess;
        resources.push_back(std::move(resource));
    }
    return resources;
}

} // namespace

std::vector<org::modules::ShaderInterfaceResource> WriteInterfaceResources()
{
    return UnorderedAccessTo(kContributorWrite);
}

std::vector<org::modules::ShaderInterfaceResource> RecordWriteInterfaceResources()
{
    return UnorderedAccessTo(kContributorRecordWrite);
}

void RegisterShaderInterfaces(org::modules::IShaderInterfaceService& service)
{
    org::modules::ShaderInterface surfaceWrite;
    surfaceWrite.id = std::string(kWriteInterface);
    surfaceWrite.include = std::string(kWriteInclude);
    surfaceWrite.resources = WriteInterfaceResources();
    service.RegisterInterface(std::move(surfaceWrite));
    // A contributor that stores records declares both (OP8.4).
    org::modules::ShaderInterface recordWrite;
    recordWrite.id = std::string(kRecordWriteInterface);
    recordWrite.include = std::string(kRecordWriteInclude);
    recordWrite.resources = RecordWriteInterfaceResources();
    service.RegisterInterface(std::move(recordWrite));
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

void DeclareClosureLighting(org::RenderPassBuilder& builder, const ClosureLightingUse& use)
{
    for (const std::string_view table : kClosureTables) builder.ShaderResource(table);
    if (use.surface) {
        for (const std::string& plane : surface::TargetNames(surface::kLightingRead)) builder.ShaderResource(std::string_view{ plane });
    }
}

} // namespace materials
