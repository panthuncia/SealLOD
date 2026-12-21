#pragma once

// The materials module's ParallelFor on the renderer's oneTBB (ORGMaterials/Slab/ParallelFor.h, which has the rules an executor
// keeps). Set once at startup with the module's shader roots (BrModuleShaderRoots.cpp), in the renderer and the preprocessors.

#include <cstddef>

namespace br::render {

	void BrMaterialsParallelFor(std::size_t count, void (*run)(void* context, std::size_t index), void* context);

	// Idempotent.
	void InstallBrMaterialsExecutor();

} // namespace br::render
