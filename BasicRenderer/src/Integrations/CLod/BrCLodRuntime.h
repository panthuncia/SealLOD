#pragma once

#include <memory>

#include <ORGClusterLOD/Runtime/CLodRuntime.h>

namespace br::render {

	// CLod's task runner over BasicRenderer's unified task scheduler (CLodHostServices::taskRunner in MakeBrCLodHostServices).
	std::shared_ptr<org::clod::ICLodTaskRunner> MakeBrCLodTaskRunner();

} // namespace br::render
