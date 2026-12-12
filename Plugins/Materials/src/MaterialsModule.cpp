#include <Materials/MaterialsModule.h>

#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <string_view>

#include <Materials/MaterialEvaluation.h>
#include <Materials/Materials.h>
#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/TextureService.h>

#include "Render/MemoryIntrospectionAPI.h"
#include "Resources/Buffers/Buffer.h"

namespace materials {

namespace {

rhi::Format ToRhiFormat(TableFormat format)
{
    switch (format) {
    case TableFormat::R32_Float: return rhi::Format::R32_Float;
    case TableFormat::R32G32_Float: return rhi::Format::R32G32_Float;
    case TableFormat::R32G32B32A32_Float: return rhi::Format::R32G32B32A32_Float;
    }
    return rhi::Format::R32_Float;
}

// Elements a classification buffer holds for `bins` bins: one per bin, two per scan block for the block sums (the pixel counts'
// sums, then the record words').
uint64_t BinBufferElements(BinBuffer buffer, uint32_t bins)
{
    if (buffer == BinBuffer::BlockSums || buffer == BinBuffer::ScannedBlockSums) return std::max(1u, 2u * evaluation::BlockCount(bins));
    return std::max(1u, bins);
}

uint32_t BinBufferStride(BinBuffer buffer)
{
    return buffer == BinBuffer::Commands ? evaluation::kCommandStride : static_cast<uint32_t>(sizeof(uint32_t));
}

constexpr BinBuffer kBinBuffers[] = { BinBuffer::PixelCounts, BinBuffer::Offsets, BinBuffer::WriteCursors, BinBuffer::RecordBases,
    BinBuffer::BlockSums, BinBuffer::ScannedBlockSums, BinBuffer::Commands };

// The Frame buffers made for each graph: one PixelRef per pixel of the extent, and the pixel total.
constexpr std::string_view kFrameBuffers[] = { evaluation::res::PixelList, evaluation::res::TotalPixelCount };

} // namespace

std::string_view BinBufferName(BinBuffer buffer)
{
    switch (buffer) {
    case BinBuffer::PixelCounts: return evaluation::res::PixelCounts;
    case BinBuffer::Offsets: return evaluation::res::Offsets;
    case BinBuffer::WriteCursors: return evaluation::res::WriteCursors;
    case BinBuffer::RecordBases: return evaluation::res::RecordBases;
    case BinBuffer::BlockSums: return evaluation::res::BlockSums;
    case BinBuffer::ScannedBlockSums: return evaluation::res::ScannedBlockSums;
    case BinBuffer::Commands: return evaluation::res::Commands;
    case BinBuffer::Count: break;
    }
    return {};
}

std::string ClassificationExportName(std::string_view classification, bool primary, std::string_view resName)
{
    if (primary) return std::string(resName);
    constexpr std::string_view prefix = "Materials::";
    const std::string_view leaf = resName.starts_with(prefix) ? resName.substr(prefix.size()) : resName;
    std::string name(prefix);
    return name.append(classification).append("::").append(leaf);
}

Module::Module(org::modules::IModuleHost* host, ModuleOptions options)
    : org::modules::facade::Module(host), m_options(std::move(options))
{
    if (m_options.classifications.empty()) throw std::invalid_argument("materials::Module: no classification instance");
    for (const std::string& name : m_options.classifications)
        if (name.empty() || name.find("::") != std::string::npos || name.find('.') != std::string::npos)
            throw std::invalid_argument("materials::Module: classification name '" + name + "' is not one segment");
    m_surfaces.resize(m_options.classifications.size());
    m_bins.resize(m_options.classifications.size());
    // Published: the classification buffers, one family per buffer and instance, all in one group, so a frame binds versions of
    // one post (one bin capacity) for all of them.
    m_publication = host ? host->GetService<org::modules::IModulePublicationService>() : nullptr;
    if (m_publication) {
        m_binGroup = m_publication->CreateGroup("Materials::Classification");
        for (size_t classification = 0; classification < m_bins.size(); ++classification) {
            for (const BinBuffer buffer : kBinBuffers) {
                org::modules::BufferFamilyDesc desc;
                desc.name = ClassificationExport(classification, BinBufferName(buffer));
                desc.elementStride = BinBufferStride(buffer);
                desc.growth = org::services::GrowthPolicy::Doubling(BinBufferElements(buffer, std::max(1u, m_options.initialBins)));
                desc.gpuWritten = true;
                desc.pool = "Materials::Classification";
                auto& bins = m_bins[classification];
                bins.family[size_t(buffer)] = m_publication->RegisterFamily(std::move(desc), m_binGroup);
                bins.resolver[size_t(buffer)] = m_publication->Resolver(bins.family[size_t(buffer)]);
            }
        }
        std::scoped_lock lock(m_binMutex);
        PostBins(std::max(1u, m_options.initialBins));
    }
    // Persistent: the tables never change, so they are made once, here, and every build provides the same objects.
    auto* textures = host ? host->GetService<org::modules::ITextureService>() : nullptr;
    if (!textures) return;
    for (const LookupTable& table : LookupTables()) {
        org::modules::ResidentTextureDesc desc;
        desc.name = std::string(table.debugName);
        desc.usageHint = "Slab Lookup Resources";
        desc.format = ToRhiFormat(table.format);
        desc.width = table.width;
        desc.height = table.height;
        desc.channels = table.channels;
        desc.bytesPerTexel = table.channels * static_cast<uint32_t>(sizeof(float));
        desc.texels = std::as_bytes(table.texels);
        m_tables.emplace_back(std::string(table.name), textures->CreateResidentTexture(desc));
    }
}

uint32_t Module::BinCapacity() const
{
    std::scoped_lock lock(m_binMutex);
    return m_binCapacity;
}

uint32_t Module::EnsureBinCapacity(uint32_t bins)
{
    std::scoped_lock lock(m_binMutex);
    if (!m_publication || bins <= m_binCapacity) return m_binCapacity;
    uint32_t capacity = std::max(1u, m_binCapacity);
    while (capacity < bins) capacity *= 2u;
    PostBins(capacity);
    return m_binCapacity;
}

void Module::PostBins(uint32_t bins)
{
    // gpuWritten: a new version holds no contents (the classification rewrites every buffer each frame), so nothing is copied.
    std::vector<std::pair<org::modules::IModulePublicationService::FamilyId, org::modules::BufferIntent>> intents;
    for (const BinFamilies& families : m_bins) {
        for (const BinBuffer buffer : kBinBuffers) {
            org::modules::BufferIntent intent;
            intent.elementCount = intent.capacity = BinBufferElements(buffer, bins);
            intents.emplace_back(families.family[size_t(buffer)], std::move(intent));
        }
    }
    m_publication->PostGroup(m_binGroup, std::move(intents));
    m_binCapacity = bins;
}

std::shared_ptr<org::IResourceResolver> Module::BinResolver(size_t classification, BinBuffer buffer) const
{
    return classification < m_bins.size() && buffer < BinBuffer::Count ? m_bins[classification].resolver[size_t(buffer)] : nullptr;
}

void Module::Describe(org::modules::facade::ManifestBuilder& manifest)
{
    manifest.Name(std::string(kModuleName));
    for (size_t classification = 0; classification < m_options.classifications.size(); ++classification) {
        for (const surface::Target& target : surface::Targets()) {
            if (!surface::IsFrameTarget(target)) continue;
            const auto kind = target.format == surface::Format::Structured ? org::ResourceKind::Buffer : org::ResourceKind::Texture;
            manifest.Export(SurfaceExport(classification, target), kind, org::ResourceLifetime::Frame);
        }
    }
    for (const LookupTable& table : LookupTables())
        manifest.Export(std::string(table.name), org::ResourceKind::Texture, org::ResourceLifetime::Persistent);
    for (size_t classification = 0; classification < m_options.classifications.size(); ++classification) {
        for (const BinBuffer buffer : kBinBuffers)
            manifest.Export(ClassificationExport(classification, BinBufferName(buffer)), org::ResourceKind::Buffer, org::ResourceLifetime::Published);
        for (const std::string_view name : kFrameBuffers)
            manifest.Export(ClassificationExport(classification, name), org::ResourceKind::Buffer, org::ResourceLifetime::Frame);
    }
}

void Module::ProvideExports(org::modules::facade::ExportSetup& exports)
{
    for (const auto& [name, table] : m_tables) exports.Provide(name, table);
    for (size_t classification = 0; classification < m_bins.size(); ++classification)
        for (const BinBuffer buffer : kBinBuffers)
            if (const auto& resolver = m_bins[classification].resolver[size_t(buffer)])
                exports.ProvideResolver(ClassificationExport(classification, BinBufferName(buffer)), resolver);
    // The surfaces: made again only for another extent, so a host's graphs of one extent (its epochs) read one set.
    const auto extent = exports.RenderExtent();
    if (!extent) return; // no extent: a build that reads a surface fails naming the export
    // The pixel list and total, for this graph: one classification's pass chain reads them within one epoch, so each graph has
    // its own (aliased with the graph's other transients), as when the host registered them per graph.
    for (size_t classification = 0; classification < m_options.classifications.size(); ++classification) {
        const std::string& instance = m_options.classifications[classification];
        auto pixelList = org::Buffer::CreateUnmaterializedStructuredBuffer(uint64_t(extent.width) * extent.height, evaluation::kPixelRefStride,
            true, false, false, rhi::HeapType::DeviceLocal);
        pixelList->SetAllowAlias(true);
        pixelList->SetName("Materials " + instance + " PixelList");
        org::memory::SetResourceUsageHint(*pixelList, "Material evaluation buffers");
        exports.Provide(ClassificationExport(classification, evaluation::res::PixelList), std::move(pixelList));
        auto total = org::Buffer::CreateUnmaterializedStructuredBuffer(1, sizeof(uint32_t), true, false, false, rhi::HeapType::DeviceLocal);
        total->SetAllowAlias(true);
        total->SetName("Materials " + instance + " TotalPixelCount");
        org::memory::SetResourceUsageHint(*total, "Material evaluation buffers");
        exports.Provide(ClassificationExport(classification, evaluation::res::TotalPixelCount), std::move(total));
    }
    std::scoped_lock lock(m_mutex);
    for (size_t classification = 0; classification < m_surfaces.size(); ++classification) {
        Surface& surface = m_surfaces[classification];
        if (surface.planes.empty() || surface.extent != extent) {
            surface.planes.clear();
            surface.extent = extent;
            surface::CreateTargets(extent.width, extent.height, [&](std::string_view name, std::shared_ptr<org::Resource> resource) {
                for (const surface::Target& target : surface::Targets()) {
                    if (target.name == name) {
                        surface.planes.emplace_back(SurfaceExport(classification, target), std::move(resource));
                        return;
                    }
                }
            });
        }
        for (const auto& [name, plane] : surface.planes) exports.Provide(name, plane);
    }
}

} // namespace materials
