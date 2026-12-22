#pragma once

#include <memory>

#include <ORGClusterLOD/Runtime/CLodPublishedState.h>

// BasicRenderer's published state as CLod reads it (ORGClusterLOD/Runtime/CLodPublishedState.h): the residency bitset is a geometry
// catalog resource of its published renderer states (CLodResidencyStorageArtifacts), and culling declares the active draw lists
// and object visibility generations its states publish.
namespace br::render {

	std::shared_ptr<const org::clod::ICLodPublishedState> MakeBrCLodPublishedState();

} // namespace br::render
