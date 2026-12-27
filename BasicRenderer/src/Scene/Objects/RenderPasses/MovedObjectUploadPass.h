#pragma once

#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Scene/Objects/MovedObjectRows.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace org { class Buffer; }

namespace br::render {

// One run of adjacent rows of one buffer, from the staging buffer.
struct MovedRowCopy {
    std::uint32_t buffer = 0; // index into kMovedRowVariants
    std::uint64_t sourceOffset = 0;
    std::uint64_t destinationOffset = 0;
    std::uint64_t size = 0;
};

// The copies that put `rows` into the object buffers, adjacent rows in one, and the staging bytes they read.
struct MovedRowUpload {
    std::vector<MovedRowCopy> copies;
    std::uint64_t stagingBytes = 0;
};
MovedRowUpload PlanMovedRowUpload(const MovedObjectRows& rows);

// This run's copies: Update writes them and the frame slot's staging buffer, and Record reads them when the pass is recorded at
// execution, as PrimaryCameraUploadRun.
struct MovedObjectUploadRun {
    std::shared_ptr<org::Buffer> staging;
    std::vector<MovedRowCopy> copies;
};

struct PreparedMovedObjectUpload {
    std::shared_ptr<const MovedObjectUploadRun> run;
    // The binding slot of each buffer's version that the frame binds; UINT32_MAX before the first publication.
    std::array<std::uint32_t, kMovedRowVariants.size()> destinationSlots{};
    bool operator==(const PreparedMovedObjectUpload&) const = default;
};

// Copies the rows of the objects that moved (UpdateContext::movedObjectRows) over the object buffer versions the frame binds, before
// every pass that reads them.
class MovedObjectUploadPass final : public org::TypedRenderGraphPass<MovedObjectUploadPass, PreparedMovedObjectUpload> {
public:
    MovedObjectUploadPass(MovedRowBuffers buffers, std::uint32_t frameSlotCount);

    void Declare(org::PassBuilder& builder);
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override;
    void Update(const org::UpdateExecutionContext& execution) override;
    void Revision(std::vector<std::uint64_t>& out) const;
    PreparedMovedObjectUpload Prepare(const org::PassPrepareContext& preparation) const;
    static bool SkipsAtExecution(const PreparedMovedObjectUpload& data, const org::PassRecordContext& recording);
    static void Record(const PreparedMovedObjectUpload& data, org::PassRecordContext& recording);

private:
    MovedRowBuffers m_buffers;
    std::array<std::uint64_t, kMovedRowVariants.size()> m_destinationIDs{}; // of the frame's versions; 0: none
    std::vector<std::shared_ptr<org::Buffer>> m_staging;                    // one per frame slot, made when first needed
    std::shared_ptr<MovedObjectUploadRun> m_run = std::make_shared<MovedObjectUploadRun>();
};

} // namespace br::render
