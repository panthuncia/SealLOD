#pragma once

#include <cstdint>
#include <memory>
#include <vector>
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include <BasicRenderer/Streaming/RootHandle.h>
#include <BasicRenderer/Streaming/SkinnedAssemblySlots.h>

class Mesh;
class Material;

namespace br::render {

struct StaticMeshTemplateRequest {
	std::shared_ptr<Mesh> mesh;
	std::shared_ptr<Material> material;
	// A hierarchy root's palette rows (Mesh::GetMaterialPalette order), each built from a material its template
	// admitted. Empty for an ordinary mesh.
	std::vector<org::clod::CLodMaterialPaletteEntry> palette;
	// With a palette: the material row whose displacement bounds the root's (StaticMaterialRequestService::
	// AcquirePaletteDisplacementRow), or the first entry's when none of its materials displaces.
	uint32_t paletteDisplacementRow = 0;
};

struct StaticMeshTemplateRegistration {
	uint32_t meshTemplateIndex = 0;
	SkinnedAssemblySlots skinnedAssemblySlots;
	org::clod::BoundingSphere skinnedAssemblyBounds{};
	float skinnedBoundsScale = 1.0f;
	bool valid = false;
	bool pendingResources = false;
	std::shared_ptr<RootRecord> root;
};


} // namespace br::render
