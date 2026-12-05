#pragma once

#include <cstdint>
#include <memory>

#include <Render/Runtime/FrameWorkQueue.h>

namespace org { class Buffer; }

namespace vsm {

// Page upgrade requests a geometry system publishes when finer geometry becomes resident (CLod streaming), so that the pages
// it covers are admitted and drawn again. A published CPU-written range stays unavailable to its producer while queued,
// reserved or submitted: the reservation owns the lease through GPU retirement.
struct UpgradeWork {
    std::shared_ptr<org::Buffer> buffer; // inputCount invalidation inputs (the VSM's upgrade input layout)
    uint32_t inputCount = 0;
    std::shared_ptr<const void> uploadLease;
};
// The queue the VSM's admission drains each frame. Copies share one queue.
using UpgradeQueue = org::runtime::FrameWorkQueue<UpgradeWork>;

} // namespace vsm
