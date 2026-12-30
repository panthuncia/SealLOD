#include "VirtualGeometry/Streaming/CLodUploadStream.h"
#include <ORGClusterLOD/Util/BoundedSpscQueue.h>

#include <cstdio>
#include <memory>
#include <vector>

// Always evaluated: the checked expressions perform the operations under test,
// so they must not disappear with NDEBUG like assert() does.
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "CLod coordinator check failed at %d: %s\n", __LINE__, #x); return __LINE__; } } while (false)

namespace {
std::shared_ptr<org::clod::CLodUploadBatch> MakeBatch(uint64_t id) {
    auto batch = std::make_shared<org::clod::CLodUploadBatch>();
    batch->ticket = std::make_shared<org::clod::CLodUploadTicket>();
    batch->ticket->batchId = id;
    batch->ticket->generation = 7;
    batch->copies.push_back({ .size = static_cast<size_t>(id) });
    return batch;
}
}

int main() {
    // Publish -> claim -> submit -> complete, including several batches sharing
    // one graph-pass signal value.
    org::clod::BoundedSpscQueue<std::shared_ptr<org::clod::CLodUploadBatch>, 16> queue;
    for (uint64_t id = 1; id <= 3; ++id) CHECK(queue.TryPush(MakeBatch(id)));

    std::vector<std::shared_ptr<org::clod::CLodUploadBatch>> claimed;
    bool allClaimed = true;
    queue.Drain([&](std::shared_ptr<org::clod::CLodUploadBatch>&& batch) {
        auto expected = org::clod::CLodUploadTicketState::Published;
        allClaimed = batch->ticket->state.compare_exchange_strong(expected, org::clod::CLodUploadTicketState::Claimed) && allClaimed;
        claimed.push_back(std::move(batch));
    });
    CHECK(allClaimed);
    CHECK(claimed.size() == 3);
    for (const auto& batch : claimed) {
        batch->ticket->completionValue.store(41, std::memory_order_relaxed);
        batch->ticket->state.store(org::clod::CLodUploadTicketState::Submitted, std::memory_order_release);
    }
    for (const auto& batch : claimed) {
        CHECK(batch->ticket->completionValue.load(std::memory_order_acquire) == 41);
        batch->ticket->state.store(org::clod::CLodUploadTicketState::Completed, std::memory_order_release);
    }

    // A compile-cancelled claim is replayed intact; copies and staging
    // ownership remain attached to the same immutable batch.
    auto replay = MakeBatch(9);
    CHECK(queue.TryPush(replay));
    std::shared_ptr<org::clod::CLodUploadBatch> consumerBatch;
    CHECK(queue.TryPop(consumerBatch));
    auto published = org::clod::CLodUploadTicketState::Published;
    CHECK(consumerBatch->ticket->state.compare_exchange_strong(published, org::clod::CLodUploadTicketState::Claimed));
    consumerBatch->ticket->state.store(org::clod::CLodUploadTicketState::Cancelled, std::memory_order_release);
    CHECK(consumerBatch->ticket->state.load(std::memory_order_acquire) == org::clod::CLodUploadTicketState::Cancelled);
    consumerBatch->ticket->state.store(org::clod::CLodUploadTicketState::Published, std::memory_order_release);
    CHECK(queue.TryPush(consumerBatch));
    std::shared_ptr<org::clod::CLodUploadBatch> replayed;
    CHECK(queue.TryPop(replayed));
    CHECK(replayed == replay);
    CHECK(replayed->copies.size() == 1 && replayed->copies[0].size == 9);

    // Lossless bounded backpressure: a seventeenth batch is retained by the
    // producer and can be published after one consumer slot opens.
    std::shared_ptr<org::clod::CLodUploadBatch> retained;
    for (uint64_t id = 100; id < 117; ++id) {
        auto batch = MakeBatch(id);
        if (!queue.TryPush(batch)) retained = std::move(batch);
    }
    CHECK(retained && queue.Depth() == 16);
    CHECK(queue.TryPop(replayed));
    CHECK(queue.TryPush(retained));
    CHECK(queue.Depth() == 16);

    return 0;
}
