#pragma once

#include <memory>

#include <CLod/Runtime/CLodRuntime.h>

namespace br::render {

	// CLod's task runner over BasicRenderer's unified task scheduler (CLodHostServices::taskRunner in MakeBrCLodHostServices).
	std::shared_ptr<clod::ICLodTaskRunner> MakeBrCLodTaskRunner();

} // namespace br::render
