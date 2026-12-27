#include "Scene/Objects/RenderPasses/MovedObjectUploadPass.h"

#include "BasicRenderer/Extensions/RenderContext.h"
#include "Interfaces/IResourceResolver.h"
#include "Render/PassBuilders.h"
#include "Render/PreparedPass.h"
#include "Resources/Buffers/Buffer.h"
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include <BasicTelemetry/Telemetry.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

namespace br::render {
namespace {
constexpr std::uint64_t MinimumStagingBytes = 64u * 1024u;
constexpr std::uint32_t NoDestination = UINT32_MAX;
}

MovedRowUpload PlanMovedRowUpload(const MovedObjectRows& rows) {
    MovedRowUpload upload;
    for (std::uint32_t buffer = 0; buffer < rows.buffers.size(); ++buffer) {
        const auto& moved = rows.buffers[buffer];
        for (std::size_t first = 0; first < moved.rows.size();) {
            std::size_t end = first + 1u;
            while (end < moved.rows.size() && moved.rows[end] == moved.rows[end - 1u] + 1u) ++end;
            upload.copies.push_back({ buffer, upload.stagingBytes + first * moved.stride, moved.rows[first] * moved.stride,
                (end - first) * moved.stride });
            first = end;
        }
        upload.stagingBytes += moved.bytes.size();
    }
    return upload;
}

MovedObjectUploadPass::MovedObjectUploadPass(MovedRowBuffers buffers, std::uint32_t frameSlotCount)
    : m_buffers(std::move(buffers)), m_staging(frameSlotCount) {}

void MovedObjectUploadPass::Declare(org::PassBuilder& builder) {
    for (const auto& buffer : m_buffers)
        if (buffer) builder.CopyDestination(*buffer);
    builder.PreferQueue(org::QueueKind::Graphics);
    // The copies are this run's (MovedObjectUploadRun). The staging buffer is not declared: it grows with what moves, and an upload
    // heap needs no barrier.
    builder.RecordAtExecution();
}

void MovedObjectUploadPass::TakeFrameValues(const org::UpdateExecutionContext& execution) {
    m_destinationIDs = {};
    const auto* update = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
    const auto objects = update && update->publishedRendererState
        ? update->publishedRendererState->drawRecords.payload.Get<PublishedObjectBufferState>() : nullptr;
    if (!objects) return;
    for (std::size_t i = 0; i < kMovedRowVariants.size(); ++i)
        if (const auto version = objects->FindVersion(kMovedRowVariants[i]); version && version->resource)
            m_destinationIDs[i] = version->resource->GetGlobalResourceID();
}

// Each run, kept recording or not. A frame slot's staging buffer is not written, nor replaced, while a run that copies from it is in
// flight (frame pacing waits for the slot's last run first).
void MovedObjectUploadPass::Update(const org::UpdateExecutionContext& execution) {
    *m_run = {};
    const auto* update = execution.hostData ? execution.hostData->Get<UpdateContext>() : nullptr;
    if (!update || !update->movedObjectRows) return;
    if (update->frameSlot >= m_staging.size()) throw std::logic_error("MovedObjectUploadPass requires a valid frame slot");
    const auto& rows = *update->movedObjectRows;
    auto upload = PlanMovedRowUpload(rows);
    if (upload.copies.empty()) return;

    auto& staging = m_staging[update->frameSlot];
    if (!staging || staging->GetSize() < upload.stagingBytes) {
        staging = org::Buffer::CreateShared(rhi::ContentLifetime::Transient, rhi::HeapType::Upload,
            std::bit_ceil((std::max)(upload.stagingBytes, MinimumStagingBytes)), false);
        staging->SetName("MovedObjectUpload_" + std::to_string(update->frameSlot));
    }
    void* mapped = nullptr;
    staging->GetAPIResource().Map(&mapped, 0, 0);
    if (!mapped) throw std::runtime_error("Failed to map the moved objects' staging buffer");
    std::uint64_t offset = 0;
    for (const auto& moved : rows.buffers) {
        if (moved.bytes.empty()) continue;
        std::memcpy(static_cast<std::byte*>(mapped) + offset, moved.bytes.data(), moved.bytes.size());
        offset += moved.bytes.size();
    }
    staging->GetAPIResource().Unmap(0, upload.stagingBytes);
    basic_telemetry::Record("BasicRenderer.MovedObjects.UploadBytes", upload.stagingBytes);
    basic_telemetry::Record("BasicRenderer.MovedObjects.Copies", upload.copies.size());
    m_run->staging = staging;
    m_run->copies = std::move(upload.copies);
}

void MovedObjectUploadPass::Revision(std::vector<std::uint64_t>& out) const {
    out.insert(out.end(), m_destinationIDs.begin(), m_destinationIDs.end());
}

PreparedMovedObjectUpload MovedObjectUploadPass::Prepare(const org::PassPrepareContext& preparation) const {
    PreparedMovedObjectUpload data;
    data.run = m_run;
    for (std::size_t i = 0; i < m_destinationIDs.size(); ++i)
        data.destinationSlots[i] = m_destinationIDs[i] != 0u ? preparation.CaptureResource(m_destinationIDs[i]).slot : NoDestination;
    return data;
}

bool MovedObjectUploadPass::SkipsAtExecution(const PreparedMovedObjectUpload& data, const org::PassRecordContext&) {
    return data.run->copies.empty();
}

void MovedObjectUploadPass::Record(const PreparedMovedObjectUpload& data, org::PassRecordContext& recording) {
    const auto& run = *data.run;
    if (run.copies.empty()) return;
    const auto source = run.staging->GetAPIResource().GetHandle();
    for (const auto& copy : run.copies) {
        const auto slot = data.destinationSlots[copy.buffer];
        if (slot == NoDestination) throw std::logic_error("MovedObjectUploadPass has rows for a buffer without a published version");
        recording.Commands().CopyBufferRegion(recording.Resolve(org::PreparedResourceReference{ slot }).GetHandle(),
            copy.destinationOffset, source, copy.sourceOffset, copy.size);
    }
}

} // namespace br::render
