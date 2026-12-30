#pragma once

#include <memory>

#include <ORGClusterLOD/Runtime/CLodPublishedState.h>

// BasicRenderer's published state as CLod reads it (ORGClusterLOD/Runtime/CLodPublishedState.h): culling declares the active draw lists
// and object visibility generations its states publish.
namespace br::render {

	std::shared_ptr<const org::clod::ICLodPublishedState> MakeBrCLodPublishedState();

} // namespace br::render
