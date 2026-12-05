#include <CLod/CLodBuildHost.h>

#include <atomic>

namespace clod {

namespace {

// Constant-initialized, so a host may install from a static initializer in any translation unit.
std::atomic<ITaskRunner*> g_taskRunner{ nullptr };
std::atomic<SkeletonReferenceValidator> g_skeletonReferenceValidator{ nullptr };

}

void SetTaskRunner(ITaskRunner* runner) noexcept {
	g_taskRunner.store(runner, std::memory_order_release);
}

ITaskRunner* GetTaskRunner() noexcept {
	return g_taskRunner.load(std::memory_order_acquire);
}

void ParallelForImpl(std::string_view name, std::size_t count, std::function<void(std::size_t)>&& body) {
	if (count == 0) {
		return;
	}
	if (ITaskRunner* runner = GetTaskRunner()) {
		runner->ParallelFor(name, count, body);
		return;
	}
	for (std::size_t i = 0; i < count; ++i) {
		body(i);
	}
}

void SetSkeletonReferenceValidator(SkeletonReferenceValidator validator) noexcept {
	g_skeletonReferenceValidator.store(validator, std::memory_order_release);
}

SkeletonReferenceValidator GetSkeletonReferenceValidator() noexcept {
	return g_skeletonReferenceValidator.load(std::memory_order_acquire);
}

} // namespace clod
