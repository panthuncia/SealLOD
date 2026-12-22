#include "Integrations/Materials/BrMaterialsExecutor.h"

#include <ORGMaterials/Slab/ParallelFor.h>

#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_arena.h>

namespace br::render {

	// In the calling thread's own arena, not the scheduler's (TaskSchedulerManager): the module may be asked for its tables before the
	// scheduler starts, and the frame arena is for frame work. Isolated: the caller can hold the guard of a function-local static
	// (org::materials::slab::ThinMediumTexels), so while it waits it must not pick up an unrelated task that asks for the same static.
	void BrMaterialsParallelFor(std::size_t count, void (*run)(void* context, std::size_t index), void* context) {
		oneapi::tbb::this_task_arena::isolate([&] {
			oneapi::tbb::parallel_for(std::size_t{ 0 }, count, [&](std::size_t i) { run(context, i); });
		});
	}

	void InstallBrMaterialsExecutor() {
		org::materials::slab::SetParallelForExecutor(&BrMaterialsParallelFor);
	}

} // namespace br::render
