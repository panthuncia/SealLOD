// The scheduler's shutdown and work that arrives during it. CPU only.
// Expected: TaskScheduler.h at SubmitBlockingIo ("False, and neither runs, for a cancelled scope and once Cleanup stops the blocking
// threads"). An operation that is accepted and never runs keeps its scope's Wait from returning.
// A task of a scope of its own holds Cleanup back, after Cleanup stopped the timer and the blocking threads. What that task submits
// must be refused, or run.
// Returns 0: passed, 1: the bug, 2: a control or the setup failed.
#include <BasicRenderer/Streaming/TaskScheduler.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <thread>

using namespace std::chrono_literals;

namespace {

template <typename Condition>
bool WaitFor(Condition&& condition) {
    for (const auto end = std::chrono::steady_clock::now() + 10s; !condition();) {
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

struct Shared {
    std::atomic_bool started{ false }, submitted{ false }, release{ false };
    std::atomic_bool ioAccepted{ false }, timerAccepted{ false }, delayedIoAccepted{ false };
    std::atomic_int ioRuns{ 0 }, timerRuns{ 0 }, delayedIoRuns{ 0 };
};

} // namespace

int main() {
    auto& scheduler = br::TaskSchedulerManager::GetInstance();
    br::TaskSchedulerManager::Config config;
    config.workerCount = 4;
    config.blockingThreadCount = 2;
    scheduler.Initialize(config);
    if (!scheduler.IsInitialized()) return 2;

    const auto shared = std::make_shared<Shared>();
    const auto scope = scheduler.CreateScope("d277");
    const auto general = scheduler.ProcessScope(br::TaskDomain::General);

    // Control: with the scheduler up, all three run.
    std::atomic_int runs{ 0 };
    const auto count = [&runs](const br::TaskContext&) { runs.fetch_add(1); };
    if (!scheduler.SubmitBlockingIo(scope, br::TaskDomain::General, "d277 control io", count, br::TaskLane::Streaming, {})
        || !scheduler.ScheduleAfter(scope, 1ms, br::TaskLane::Streaming, br::TaskDomain::General, "d277 control timer", count)
        || !scheduler.ScheduleBlockingIoAfter(scope, 1ms, br::TaskDomain::General, "d277 control delayed io", count)
        || !WaitFor([&] { return runs.load() == 3; })) {
        std::puts("CONTROL FAILED: not every operation ran while the scheduler was up");
        std::fflush(nullptr);
        std::_Exit(2);
    }

    const bool holding = scheduler.Submit(scope, br::TaskLane::Streaming, br::TaskDomain::General, "d277 hold", [shared, scope, general](const br::TaskContext&) {
        auto& tasks = br::TaskSchedulerManager::GetInstance();
        shared->started = true;
        // Cleanup cancels the process scopes first, then stops its threads. Those have nothing to do, and end at once.
        if (!WaitFor([&] { return general.StopRequested(); })) return;
        std::this_thread::sleep_for(500ms);
        shared->ioAccepted = tasks.SubmitBlockingIo(scope, br::TaskDomain::General, "d277 io",
            [shared](const br::TaskContext&) { shared->ioRuns.fetch_add(1); }, br::TaskLane::Streaming, {});
        shared->timerAccepted = tasks.ScheduleAfter(scope, 1ms, br::TaskLane::Streaming, br::TaskDomain::General, "d277 timer",
            [shared](const br::TaskContext&) { shared->timerRuns.fetch_add(1); });
        shared->delayedIoAccepted = tasks.ScheduleBlockingIoAfter(scope, 1ms, br::TaskDomain::General, "d277 delayed io",
            [shared](const br::TaskContext&) { shared->delayedIoRuns.fetch_add(1); });
        shared->submitted = true;
        (void)WaitFor([&] { return shared->release.load(); });
    });
    if (!holding || !WaitFor([&] { return shared->started.load(); })) {
        std::puts("SETUP FAILED: the task that holds Cleanup back did not start");
        std::fflush(nullptr);
        std::_Exit(2);
    }
    std::thread cleanup([&] { scheduler.Cleanup(); });
    int result = 0;
    if (!WaitFor([&] { return shared->submitted.load(); })) {
        std::puts("SETUP FAILED: Cleanup did not begin");
        result = 2;
    } else {
        std::this_thread::sleep_for(200ms);  // for what was accepted to run
        const auto check = [&result](const char* what, bool accepted, int ran) {
            if (accepted == (ran == 1)) return;
            std::printf("BUG %s: accepted %d, ran %d times\n", what, accepted, ran);
            result = 1;
        };
        check("SubmitBlockingIo", shared->ioAccepted, shared->ioRuns);
        check("ScheduleAfter", shared->timerAccepted, shared->timerRuns);
        check("ScheduleBlockingIoAfter", shared->delayedIoAccepted, shared->delayedIoRuns);
    }
    shared->release = true;
    cleanup.join();
    // With nothing left behind, the scope's Wait returns.
    if (!result && !scope.Idle()) {
        std::puts("BUG: the scope still counts work after Cleanup");
        result = 1;
    }
    if (!result) std::puts("PASS");
    std::fflush(nullptr);
    std::_Exit(result);
}
