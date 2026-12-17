#include <Materials/MaterialsModule.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <string_view>

#include <Materials/MaterialBindingSpans.h>
#include <Materials/MaterialEvaluation.h>
#include <Materials/MaterialInstanceData.h>
#include <Materials/ProgramFeedback.h>
#include <SlabCore/MaterialFeedback.h>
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

// The Frame buffers made for each graph: one PixelRef per pixel of the extent, and the pixel total; the compose lists and their
// commands (OP7.6).
constexpr std::string_view kFrameBuffers[] = { evaluation::res::PixelList, evaluation::res::TotalPixelCount, evaluation::res::ComposeList,
    evaluation::res::ComposeCommands, evaluation::res::ComposeFormCommands };

// The program storage group's families: the capacities the host's tables started with before (BasicRenderer's program table).
struct ProgramSpec { ProgramBuffer buffer; uint32_t stride; uint64_t capacity; };
constexpr ProgramSpec kProgramGroup[] = {
    { ProgramBuffer::Rows, sizeof(MaterialInstanceRow), 64u },
    { ProgramBuffer::Constants, 16u, 1024u },
    { ProgramBuffer::Spans, sizeof(MaterialBindingSpanEntry), 256u },
    { ProgramBuffer::DynamicOffsets, sizeof(uint32_t), 64u },
    { ProgramBuffer::Dynamic, 16u, 16u },
    { ProgramBuffer::InstanceRecords, 16u, 16u },
    { ProgramBuffer::ComposePlans, sizeof(uint32_t), 64u },
    { ProgramBuffer::BinRecordWords, sizeof(uint32_t), 256u },
};

// A whole image of `elements`; with `atLeastOne`, an empty table is one zeroed element.
template <class T>
org::modules::BufferIntent ImageIntent(std::span<const T> elements, bool atLeastOne = false)
{
    org::modules::BufferIntent intent;
    intent.elementCount = atLeastOne ? std::max<size_t>(elements.size(), 1u) : elements.size();
    intent.image.resize(intent.elementCount * sizeof(T));
    if (!elements.empty()) std::memcpy(intent.image.data(), elements.data(), elements.size() * sizeof(T));
    return intent;
}

} // namespace

std::string ProgramBufferExportName(ProgramBuffer buffer)
{
    switch (buffer) {
    case ProgramBuffer::Rows: return std::string(programs::res::Rows);
    case ProgramBuffer::Constants: return std::string(programs::res::Constants);
    case ProgramBuffer::Spans: return std::string(programs::res::Spans);
    case ProgramBuffer::DynamicOffsets: return std::string(programs::res::DynamicOffsets);
    case ProgramBuffer::Dynamic: return std::string(programs::res::Dynamic);
    case ProgramBuffer::InstanceRecords: return std::string(programs::res::InstanceRecords);
    case ProgramBuffer::ComposePlans: return std::string(programs::res::ComposePlans);
    case ProgramBuffer::BinRecordWords: return std::string(evaluation::res::BinRecordWords);
    case ProgramBuffer::Footprints: return std::string(programs::res::Footprints);
    case ProgramBuffer::RecordPool: return surface::ExportName(surface::plane::RecordPool);
    case ProgramBuffer::RecordCursor: return surface::ExportName(surface::plane::RecordCursor);
    case ProgramBuffer::Count: break;
    }
    return {};
}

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
        {
            std::scoped_lock lock(m_binMutex);
            PostBins(std::max(1u, m_options.initialBins));
        }
        // The program storage group. Its first post is the host's (PostProgramStorage), once its own families have joined.
        m_programGroup = m_publication->CreateGroup("Materials::Programs");
        for (const ProgramSpec& spec : kProgramGroup) {
            org::modules::BufferFamilyDesc desc;
            desc.name = ProgramBufferExportName(spec.buffer);
            desc.elementStride = spec.stride;
            desc.growth = org::services::GrowthPolicy::Doubling(m_options.minimumTableCapacity != 0u ? m_options.minimumTableCapacity : spec.capacity);
            m_programFamilies[size_t(spec.buffer)] = m_publication->RegisterFamily(std::move(desc), m_programGroup);
        }
        // The families the GPU writes, each posted on its own when it grows: the pool is rewritten every frame; the cursor and
        // the footprints keep what the GPU writes, from the contents a version starts with.
        struct FeedbackSpec { ProgramBuffer buffer; uint64_t capacity; bool gpuWritten; };
        const FeedbackSpec feedback[] = {
            { ProgramBuffer::RecordPool, surface::kRecordPoolInitialWords, true },
            { ProgramBuffer::RecordCursor, surface::kRecordCursorWords, false },
            { ProgramBuffer::Footprints, FootprintFeedback{}.Words(), false },
        };
        for (const FeedbackSpec& spec : feedback) {
            org::modules::BufferFamilyDesc desc;
            desc.name = ProgramBufferExportName(spec.buffer);
            desc.elementStride = sizeof(uint32_t);
            desc.growth = org::services::GrowthPolicy::Doubling(spec.capacity);
            desc.gpuWritten = spec.gpuWritten;
            desc.gpuModified = !spec.gpuWritten;
            m_programFamilies[size_t(spec.buffer)] = m_publication->RegisterFamily(std::move(desc));
        }
        for (size_t buffer = 0; buffer < size_t(ProgramBuffer::Count); ++buffer)
            m_programResolvers[buffer] = m_publication->Resolver(m_programFamilies[buffer]);
        GrowRecordPool(surface::kRecordPoolInitialWords);
        // The cursor starts zeroed. The demand readback runs after whichever graph runs next, which in the first frames can be one
        // without the classification, so an unwritten cursor was read back as demand: once, 0xE0000000 words, a 16 GB pool and a
        // failed submission (Materials_Cutover.md stage 2c).
        const std::vector<uint32_t> cursor(surface::kRecordCursorWords, 0u);
        m_publication->Post(m_programFamilies[size_t(ProgramBuffer::RecordCursor)], ImageIntent(std::span<const uint32_t>(cursor)));
        PostFootprints(FootprintFeedback{}.Words(), slab::mg::kFootprintNone);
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

Module::FamilyId Module::RegisterProgramHostFamily(org::modules::BufferFamilyDesc desc)
{
    return m_publication ? m_publication->RegisterFamily(std::move(desc), m_programGroup) : 0u;
}

void Module::PostProgramStorage(const ProgramStorage& storage, std::span<const uint32_t> binRecordWords, Intents hostIntents)
{
    if (!m_publication) return;
    const auto add = [&](ProgramBuffer buffer, org::modules::BufferIntent intent) {
        hostIntents.emplace_back(m_programFamilies[size_t(buffer)], std::move(intent));
    };
    // A table without entries keeps one zeroed element (the instance records' header alone: capacity 0).
    add(ProgramBuffer::Rows, ImageIntent(std::span<const MaterialInstanceRow>(storage.rows), true));
    add(ProgramBuffer::Constants, ImageIntent(std::span<const ProgramStorage::Row16>(storage.constants), true));
    add(ProgramBuffer::Spans, ImageIntent(std::span<const MaterialBindingSpanEntry>(storage.spans), true));
    add(ProgramBuffer::DynamicOffsets, ImageIntent(std::span<const uint32_t>(storage.dynamicOffsets)));
    add(ProgramBuffer::Dynamic, ImageIntent(std::span<const ProgramStorage::Row16>(storage.dynamic), true));
    add(ProgramBuffer::InstanceRecords, ImageIntent(std::span<const ProgramStorage::Row16>(storage.instanceRecords), true));
    add(ProgramBuffer::ComposePlans, ImageIntent(std::span<const uint32_t>(storage.composePlans), true));
    add(ProgramBuffer::BinRecordWords, ImageIntent(binRecordWords));
    m_publication->PostGroup(m_programGroup, std::move(hostIntents));
}

uint32_t Module::RecordPoolWords() const
{
    return m_recordPoolWords.load(std::memory_order_acquire);
}

void Module::GrowRecordPool(uint32_t words)
{
    if (!m_publication) return;
    org::modules::BufferIntent pool;
    pool.elementCount = pool.capacity = words;
    m_publication->Post(m_programFamilies[size_t(ProgramBuffer::RecordPool)], std::move(pool));
    m_recordPoolWords.store(words, std::memory_order_release);
}

void Module::PostFootprints(uint32_t words, uint32_t value)
{
    if (!m_publication) return;
    const std::vector<uint32_t> image(words, value);
    m_publication->Post(m_programFamilies[size_t(ProgramBuffer::Footprints)], ImageIntent(std::span<const uint32_t>(image)));
}

std::shared_ptr<org::IResourceResolver> Module::ProgramResolver(ProgramBuffer buffer) const
{
    return buffer < ProgramBuffer::Count ? m_programResolvers[size_t(buffer)] : nullptr;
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
    for (size_t buffer = 0; buffer < size_t(ProgramBuffer::Count); ++buffer)
        manifest.Export(ProgramBufferExportName(ProgramBuffer(buffer)), org::ResourceKind::Buffer, org::ResourceLifetime::Published);
}

void Module::ProvideExports(org::modules::facade::ExportSetup& exports)
{
    for (const auto& [name, table] : m_tables) exports.Provide(name, table);
    for (size_t classification = 0; classification < m_bins.size(); ++classification)
        for (const BinBuffer buffer : kBinBuffers)
            if (const auto& resolver = m_bins[classification].resolver[size_t(buffer)])
                exports.ProvideResolver(ClassificationExport(classification, BinBufferName(buffer)), resolver);
    for (size_t buffer = 0; buffer < size_t(ProgramBuffer::Count); ++buffer)
        if (m_programResolvers[buffer]) exports.ProvideResolver(ProgramBufferExportName(ProgramBuffer(buffer)), m_programResolvers[buffer]);
    // The surfaces: made again only for another extent, so a host's graphs of one extent (its epochs) read one set.
    const auto extent = exports.RenderExtent();
    if (!extent) return; // no extent: a build that reads a surface fails naming the export
    // The pixel list and total, for this graph: one classification's pass chain reads them within one epoch, so each graph has
    // its own (aliased with the graph's other transients), as when the host registered them per graph.
    for (size_t classification = 0; classification < m_options.classifications.size(); ++classification) {
        const std::string& instance = m_options.classifications[classification];
        auto pixelList = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Transient, uint64_t(extent.width) * extent.height, evaluation::kPixelRefStride,
            true, false, false, rhi::HeapType::DeviceLocal);
        pixelList->SetAllowAlias(true);
        pixelList->SetName("Materials " + instance + " PixelList");
        org::memory::SetResourceUsageHint(*pixelList, "Material evaluation buffers");
        exports.Provide(ClassificationExport(classification, evaluation::res::PixelList), std::move(pixelList));
        auto total = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Transient, 1, sizeof(uint32_t), true, false, false, rhi::HeapType::DeviceLocal);
        total->SetAllowAlias(true);
        total->SetName("Materials " + instance + " TotalPixelCount");
        org::memory::SetResourceUsageHint(*total, "Material evaluation buffers");
        exports.Provide(ClassificationExport(classification, evaluation::res::TotalPixelCount), std::move(total));
        const auto frameBuffer = [&](std::string_view name, uint64_t elements, uint32_t stride, std::string_view label) {
            auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Transient, elements, stride, true, false, false, rhi::HeapType::DeviceLocal);
            buffer->SetAllowAlias(true);
            buffer->SetName("Materials " + instance + " " + std::string(label));
            org::memory::SetResourceUsageHint(*buffer, "Material evaluation buffers");
            exports.Provide(ClassificationExport(classification, name), std::move(buffer));
        };
        frameBuffer(evaluation::res::ComposeList, uint64_t(evaluation::kComposeLists) * extent.width * extent.height, sizeof(uint32_t), "ComposeList");
        frameBuffer(evaluation::res::ComposeCommands, evaluation::kCommandStride / sizeof(uint32_t), sizeof(uint32_t), "ComposeCommands");
        frameBuffer(evaluation::res::ComposeFormCommands, evaluation::kCommandStride / sizeof(uint32_t), sizeof(uint32_t), "ComposeFormCommands");
    }
    std::scoped_lock lock(m_mutex);
    for (size_t classification = 0; classification < m_surfaces.size(); ++classification) {
        Surface& surface = m_surfaces[classification];
        if (surface.planes.empty() || surface.extent != extent) {
            surface.planes.clear();
            surface.extent = extent;
            for (const surface::Target& target : surface::Targets()) {
                if (!surface::IsFrameTarget(target)) continue;
                surface.planes.emplace_back(SurfaceExport(classification, target),
                    m_transients.Make([&target, extent, stride = m_options.surfaceRecordStride] {
                        return surface::CreateTarget(target, extent.width, extent.height, stride);
                    }));
            }
        }
        for (const auto& [name, plane] : surface.planes) exports.ProvideResolver(name, plane);
    }
}

} // namespace materials
