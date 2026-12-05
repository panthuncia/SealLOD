#pragma once

// What CLod's builder and cache store ask of their host: a task runner for the builder's parallel loops, and a check of the
// skeleton references cached assemblies carry. Both are process-wide and optional: without a runner every loop runs on the
// calling thread, and without a validator every reference is accepted. BasicRenderer installs both
// (br::InstallCLodHostServices, BasicRenderer/Assets/ClusterLODTypes.h).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <CLod/CLodSourceTypes.h>

namespace clod {

class ITaskRunner {
public:
	virtual ~ITaskRunner() = default;
	// Calls body(i) once for every i in [0, count), possibly on several threads at once, and returns when every call has
	// returned. A body may call ParallelFor again. name labels the loop for profiling.
	virtual void ParallelFor(std::string_view name, std::size_t count, const std::function<void(std::size_t)>& body) = 0;
};

// The runner CLod uses from now on; null runs every loop on the calling thread. The host keeps it alive while CLod may build.
void SetTaskRunner(ITaskRunner* runner) noexcept;
ITaskRunner* GetTaskRunner() noexcept;

void ParallelForImpl(std::string_view name, std::size_t count, std::function<void(std::size_t)>&& body);

// CLod's parallel loop: func(i) for every i in [0, count), through the installed runner. func is copied once and the copy is
// shared by every call.
template <typename Func>
void ParallelFor(std::string_view name, std::size_t count, Func&& func) {
	using Callable = std::decay_t<Func>;
	Callable callable = std::forward<Func>(func);
	ParallelForImpl(name, count, [callable = std::move(callable)](std::size_t i) mutable { callable(i); });
}

// Returns false (and a reason in error when it is not null) when a cached assembly's skeleton reference no longer names a
// valid skeleton: the cache store then treats the entry as stale.
using SkeletonReferenceValidator = bool (*)(const SkeletonReference& reference, std::string* error);

void SetSkeletonReferenceValidator(SkeletonReferenceValidator validator) noexcept;
SkeletonReferenceValidator GetSkeletonReferenceValidator() noexcept;

} // namespace clod
